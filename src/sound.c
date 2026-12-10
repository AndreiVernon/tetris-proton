#include "pico/stdlib.h"
#include "hardware/pwm.h"
#include "hardware/dma.h"
#include "hardware/clocks.h"
#include "hardware/sync.h"
#include "sound.h"
#include "audio_data.h"
#include "board.h"
#include "multiplayer.h"
#include "main.h"

#define SAMPLE_RATE 44100
#define BUFFER_SIZE 256
//PWM periods per sample: a carrier at 3x the sample rate (~132 kHz) is far easier to filter out,
//and noise shaping across the periods moves rounding noise out of the audible band
#define PWM_PER_SAMPLE 3
#define BUFFER_WORDS (BUFFER_SIZE * PWM_PER_SAMPLE)
//power-on ramp to the midpoint, so the speaker doesn't pop
#define RAMP_US 100000

static uint32_t audiobuffer[2][BUFFER_WORDS];
static int32_t mix[BUFFER_SIZE];

int song_volume = SONG_VOLUME_DEFAULT;
int sfx_volume = SFX_VOLUME_DEFAULT;
bool song_paused = false;
int song_choice = SONG_CHOICE_DEFAULT;

typedef struct {
    const uint8_t *data;
    uint32_t len, pos;
} stream_t;

//G.711 mu-law byte -> 16-bit sample
static int16_t mulaw[256];

static stream_t song;

//start/end pointers: track lengths are only known at link time
typedef struct {
    const uint8_t *data;
    const uint8_t *end;
} audio_track;

#define TRACK(name) {name##_DATA, name##_DATA_END}

static const audio_track songs[] = {
    TRACK(SILENCE),
    TRACK(THEMEA),
    #if FAST_MODE
    TRACK(SILENCE),
    TRACK(SILENCE),
    #else
    TRACK(THEMEB),
    TRACK(THEMEC),
    #endif
    TRACK(TITLE),
    #if FAST_MODE
    TRACK(SILENCE),
    #else
    TRACK(ENDING),
    #endif
};

static const audio_track sfx[] = {
    TRACK(SILENCE),
    TRACK(CLEAR),
    TRACK(CLEAR4),
    TRACK(GAME_OVER),
    TRACK(GAME_START),
    TRACK(MOVE),
    TRACK(ROTATE),
    TRACK(PIECE_LOCK),
    TRACK(SELECT_OPTION),
    TRACK(SWITCH_OPTION),
    TRACK(STAGE_CLEAR),
    TRACK(TOUCH_SURFACE),
    TRACK(GARBAGE),
    TRACK(PAUSE),
    TRACK(SOFT_DROP),
    TRACK(GAME_WIN),
};

#define NUM_SONGS (sizeof(songs) / sizeof(songs[0]))
#define NUM_SFX (sizeof(sfx) / sizeof(sfx[0]))
//one voice per sound effect: replaying an effect restarts it, different effects overlap
static stream_t voices[NUM_SFX];

static int dma_chan[2];
static uint32_t pwm_period;
//rounding error carried to the next PWM period, in 1/65536ths of a level
static int32_t shape_err;

//both consoles play into the same speakers, so while linked they share one song. The leader picks
//it and keeps the timeline; the follower plays it at the leader's position, pauses included.
//A console with its music off leaves the link.
#define SYNC_EVERY 16      //buffers, ~93 ms
#define PEER_TIMEOUT 8     //sync periods
//samples from reading a position to the other console handling it: 7 bytes plus the UART receive timeout
#define LINK_DELAY (((7 * 10 + 32) * SAMPLE_RATE + MP_BAUD / 2) / MP_BAUD)
#define SYNC_DEADBAND 32
#define SYNC_JUMP 512      //smaller offsets slew one sample per buffer (0.4% speed, inaudible)
#define WANT_GAME 0x8
#define WANT_PREVIEW 6     //the audio page's preview of song_choice
#define NO_WANT 7          //starting up

static int cur_song = SILENCE_SONG;
static bool cur_game;
static bool music_off;
static bool sleeping;      //music off too, until woken
static uint8_t my_want = NO_WANT, peer_want = NO_WANT;  //song | WANT_GAME
static bool peer_present;
static bool peer_paused;
static bool sent_paused;
static int peer_silent = PEER_TIMEOUT;
//A stays quiet after starting so B times out and keeps its song, and A joins it
static int quiet_ticks = PEER_TIMEOUT;
static int peer_song = -1; //-1 if unknown
static uint32_t peer_pos, peer_pos_us;
static int song_slew;      //samples to skip (+) or repeat (-) to line up with the leader
static uint32_t pos_acc;
static int pos_nibbles;
static int sync_count;
static bool audio_ready;   //sync messages can arrive before the audio is set up
static bool want_chosen;   //follow song_choice when it changes

#define SETTINGS_CHANGED 0x1  //just changed by the player
#define SETTINGS_TOUCHED 0x2  //not the startup defaults
#define SETTINGS_NIBBLES 6    //song choice, music vol, sfx vol, then the display settings
static bool settings_touched;
static uint32_t settings_acc;
static int settings_nibbles;

static void set_want(int id);
static void apply_audio_settings();
static void send_settings(bool changed);

static bool in_game_mine() { return my_want & WANT_GAME; }
static bool in_game_theirs() { return peer_present && (peer_want & WANT_GAME); }

static bool leading() {
    if (!peer_present) return true;
    if (in_game_mine() != in_game_theirs()) return in_game_mine();
    return !board_is_b;
}

//must match music/convert_audio.py
static void init_mulaw() {
    for (int byte = 0; byte < 256; byte++) {
        const uint8_t b = ~byte;
        const int32_t sample = ((((b & 0x0F) << 3) + 0x84) << ((b >> 4) & 7)) - 0x84;
        mulaw[byte] = (b & 0x80) ? -sample : sample;
    }
}

static void stream_start(stream_t *s, const audio_track *track) {
    s->data = track->data;
    s->len = track->end - track->data;
    s->pos = 0;
}

//mix audio and fill the buffer. we produce packed 32-bit words:
//low 16 bits -> channel A compare, high 16 bits -> channel B compare
static void __not_in_flash_func(fill_audio_buffer)(int buffer_index) {
    //16-bit sample * gain = PWM level offset in 1/65536ths
    const int32_t song_gain = song_volume * pwm_period / 200;
    const int32_t sfx_gain = sfx_volume * pwm_period / 200;

    //pausing holds the song's place, unless both consoles are in games: then it only mutes
    const bool copy_pause = !in_game_mine() && in_game_theirs() && peer_paused;
    const bool both_games = in_game_mine() && in_game_theirs();
    if (copy_pause || (song_paused && !both_games)) {
        for (int i = 0; i < BUFFER_SIZE; i++) mix[i] = 0;
    } else {
        if (song_slew > 0) {
            song_slew--;
            if (++song.pos >= song.len) song.pos = 0;
        } else if (song_slew < 0) {
            song_slew++;
            song.pos = (song.pos ? song.pos : song.len) - 1;
        }

        const int32_t gain = song_paused ? 0 : song_gain;
        for (int i = 0; i < BUFFER_SIZE; i++) {
            mix[i] = mulaw[song.data[song.pos]] * gain;
            if (++song.pos >= song.len) song.pos = 0;
        }
    }

    for (uint32_t v = 1; v < NUM_SFX; v++) {
        stream_t *voice = &voices[v];
        uint32_t n = voice->len - voice->pos;
        if (n > BUFFER_SIZE) n = BUFFER_SIZE;
        const uint8_t *p = voice->data + voice->pos;
        for (uint32_t i = 0; i < n; i++) mix[i] += mulaw[p[i]] * sfx_gain;
        voice->pos += n;
    }

    //first-order noise shaping: each period's rounding error is added to the next period
    const int32_t top = (int32_t)pwm_period << 16;
    const int32_t mid = top / 2;
    uint32_t *out = audiobuffer[buffer_index];
    int32_t err = shape_err;
    for (int i = 0; i < BUFFER_SIZE; i++) {
        int32_t v = mid + mix[i];
        if (v < 0) v = 0;
        else if (v > top) v = top;
        for (int k = 0; k < PWM_PER_SAMPLE; k++) {
            const int32_t t = v + err;
            int32_t level = (t + 0x8000) >> 16;
            if (level < 0) level = 0;
            else if (level > (int32_t)pwm_period) level = pwm_period;
            err = t - (level << 16);
            *out++ = ((uint32_t)level << 16) | (uint32_t)level;
        }
    }
    shape_err = err;
}

static void init_audio_pwm() {
    gpio_set_function(board.audio, GPIO_FUNC_PWM);
    //strongest drive: the pin's own resistance (different high vs low) stays small next to the filter's first resistor
    gpio_set_drive_strength(board.audio, GPIO_DRIVE_STRENGTH_12MA);
    const uint slice_num = pwm_gpio_to_slice_num(board.audio);
    const uint chan = pwm_gpio_to_channel(board.audio);

    const uint32_t per_sample = SAMPLE_RATE * PWM_PER_SAMPLE;
    pwm_period = (clock_get_hz(clk_sys) + per_sample / 2) / per_sample;

    pwm_set_wrap(slice_num, pwm_period - 1);
    pwm_set_clkdiv(slice_num, 1.0f);
    pwm_set_chan_level(slice_num, chan, 0);
    pwm_set_enabled(slice_num, true);

    const uint32_t mid = pwm_period / 2;
    for (uint32_t level = 1; level <= mid; level++) {
        pwm_set_chan_level(slice_num, chan, level);
        busy_wait_us(RAMP_US / mid);
    }
}

//samples mixed but not played yet; call with interrupts off or from an interrupt
static uint32_t queued_samples() {
    uint32_t queued = 0;
    for (int i = 0; i < 2; i++) {
        if (dma_channel_is_busy(dma_chan[i])) {
            queued += (dma_channel_hw_addr(dma_chan[i])->transfer_count & DMA_CH0_TRANS_COUNT_COUNT_BITS) / PWM_PER_SAMPLE;
        } else if (!dma_channel_get_irq0_status(dma_chan[i])) {
            queued += BUFFER_SIZE;  //refilled and waiting; a finished one still waiting for its refill holds nothing
        }
    }
    return queued;
}

//the song sample at the output pin right now
static uint32_t song_output_pos() {
    return (song.pos + song.len - queued_samples() % song.len) % song.len;
}

static void start_song(int id) {
    cur_song = id;
    stream_start(&song, &songs[id]);
    song_slew = 0;
}

static void join_song(int id, uint32_t out_pos) {
    start_song(id);
    song.pos = (out_pos + queued_samples()) % song.len;
}

static void send_pause() {
    sent_paused = song_paused;
    mp_send_msg_packed(mp_msg_ctrl, sent_paused ? mp_ctrl_music_paused : mp_ctrl_music_playing);
}

//position first: A needs B's before acting on B's request
static void broadcast_song() {
    const uint32_t pos = song_output_pos();
    for (int shift = 20; shift >= 0; shift -= 4) mp_send_msg_packed(mp_msg_music_pos, (pos >> shift) & 0xF);
    mp_send_msg_packed(mp_msg_music_now, cur_song | (cur_game ? WANT_GAME : 0));
    mp_send_msg_packed(mp_msg_music_want, my_want);
    send_pause();
}

//game song > game silence (start jingle, crash) > audio page preview > menu song or silence > nothing yet
static int want_rank(uint8_t want) {
    if ((want & 7) == NO_WANT) return 0;
    if (want & WANT_GAME) return (want & 7) == SILENCE_SONG ? 3 : 4;
    return (want & 7) == WANT_PREVIEW ? 2 : 1;
}

static int want_song(uint8_t want) {
    int id = want & 7;
    if (id == WANT_PREVIEW) id = song_choice < (int)NUM_SONGS ? song_choice : SILENCE_SONG;
    return id;
}

static uint32_t peer_pos_now() {
    const uint32_t us = time_us_32() - peer_pos_us;
    return peer_pos + LINK_DELAY + (uint32_t)((uint64_t)us * SAMPLE_RATE / 1000000);
}

//leader only
static void choose_song(bool newest_is_peer) {
    const int mine = want_song(my_want), theirs = want_song(peer_want);
    const int rank_mine = want_rank(my_want), rank_theirs = want_rank(peer_want);
    int next;

    if (!peer_present || in_game_mine() != in_game_theirs()) {
        next = mine;
    } else if (rank_mine != rank_theirs) {
        next = rank_mine > rank_theirs ? mine : theirs;
    } else if (mine == theirs) {
        next = mine;
    } else if (rank_mine == 4 && (cur_song == mine || cur_song == theirs)) {
        //both in games: whoever started first keeps their song, and the other takes it as its own
        next = cur_song;
        my_want = cur_song | WANT_GAME;
    } else {
        //both in menus: the newest request wins
        next = newest_is_peer ? theirs : mine;
    }
    cur_game = (next == mine ? rank_mine : rank_theirs) == 4;
    if (next == NO_WANT || music_off) next = SILENCE_SONG;

    if (next == cur_song) return;
    if (peer_present && peer_song == next) join_song(next, peer_pos_now());
    else start_song(next);
    if ((board_is_b || !quiet_ticks) && !music_off) broadcast_song();
}

void sound_peer_want(uint8_t want) {
    if (!audio_ready || music_off) return;
    if (!board_is_b) peer_silent = 0;  //B hears A through its "now playing" instead
    if (want == peer_want && (board_is_b || peer_present)) return;

    //B appearing counts as the newest request, unless A is the one starting up or turning its music on
    const bool newest_is_peer = peer_present || !quiet_ticks;
    if (!board_is_b) {
        peer_present = true;
        quiet_ticks = 0;
    }
    peer_want = want;
    if (leading()) choose_song(newest_is_peer);
}

void sound_peer_pause(uint8_t paused) {
    if (!audio_ready || music_off) return;
    peer_paused = paused & 1;
}

void sound_peer_pos_nibble(uint8_t nibble) {
    pos_acc = ((pos_acc << 4) | nibble) & 0xFFFFFF;
    if (pos_nibbles < 7) pos_nibbles++;
}

static void forget_peer() {
    peer_present = false;
    peer_paused = false;
    peer_want = NO_WANT;
    peer_silent = PEER_TIMEOUT;
    peer_song = -1;
    song_slew = 0;
}

void sound_peer_off() {
    if (!audio_ready || music_off) return;
    forget_peer();
    choose_song(false);
}

//the leader notes the other console's song to join it later; the follower syncs to it
void sound_peer_now(uint8_t now) {
    const bool whole = pos_nibbles == 6;  //a lost or extra nibble makes the position garbage
    pos_nibbles = 0;
    if (!whole || !audio_ready || music_off) return;

    uint8_t id = now & 7;
    if (id >= NUM_SONGS) id = SILENCE_SONG;
    peer_song = id;
    peer_pos = pos_acc;
    peer_pos_us = time_us_32();

    if (board_is_b) {
        peer_silent = 0;
        const bool appeared = !peer_present;
        peer_present = true;
        if (appeared && leading()) choose_song(false);
    }
    if (leading()) return;

    //take the game song as our own, so it stays if the other console leaves its game first
    if (in_game_mine() && (now & WANT_GAME)) my_want = id | WANT_GAME;
    cur_game = now & WANT_GAME;

    const uint32_t target = (pos_acc + LINK_DELAY) % (uint32_t)(songs[id].end - songs[id].data);
    if (id != cur_song) {
        join_song(id, target);
        return;
    }
    if (peer_paused && !in_game_mine()) return;  //both held in place while copying a paused game

    int32_t err = (int32_t)song_output_pos() - (int32_t)target;
    if (err > (int32_t)song.len / 2) err -= song.len;
    if (err < -(int32_t)song.len / 2) err += song.len;

    if (err > SYNC_JUMP || err < -SYNC_JUMP) join_song(id, target);
    else if (err > SYNC_DEADBAND || err < -SYNC_DEADBAND) song_slew = -err;
    else song_slew = 0;
}

//everything asked for on the game screen counts as the game's, including its silences
static void set_want(int id) {
    if (id == PREVIEW_SONG) {
        id = WANT_PREVIEW;  //resolved when choosing, so it follows the shared song_choice
    } else {
        if (id == CHOSEN_SONG) id = song_choice;
        if (id < 0 || id >= (int)NUM_SONGS) id = SILENCE_SONG;
    }
    my_want = id | (cur_screen == game_screen ? WANT_GAME : 0);
    if (!music_off) mp_send_msg_packed(mp_msg_music_want, my_want);
    if (leading()) choose_song(false);
}

static void apply_audio_settings() {
    const bool off = sleeping || song_choice == SILENCE_SONG || song_volume == 0;
    if (off != music_off) {
        music_off = off;
        forget_peer();
        if (off) mp_send_msg_packed(mp_msg_ctrl, mp_ctrl_music_off);
        else quiet_ticks = PEER_TIMEOUT;  //A: hear where B is before taking over the shared song again
    }

    if (want_chosen) set_want(CHOSEN_SONG);
    else if (leading()) choose_song(false);
}

static void send_settings(bool changed) {
    const uint32_t display = display_settings_packed();
    mp_send_msg_packed(mp_msg_settings, song_choice);
    mp_send_msg_packed(mp_msg_settings, song_volume / VOLUME_STEP);
    mp_send_msg_packed(mp_msg_settings, sfx_volume / VOLUME_STEP);
    for (int shift = 8; shift >= 0; shift -= 4) mp_send_msg_packed(mp_msg_settings, (display >> shift) & 0xF);
    mp_send_msg_packed(mp_msg_settings_end, (changed ? SETTINGS_CHANGED : 0) | (settings_touched ? SETTINGS_TOUCHED : 0));
}

void sound_peer_settings(uint8_t nibble) {
    settings_acc = (settings_acc << 4) | nibble;
    if (settings_nibbles < SETTINGS_NIBBLES + 1) settings_nibbles++;
}

void sound_peer_settings_end(uint8_t flags) {
    const bool whole = settings_nibbles == SETTINGS_NIBBLES;
    settings_nibbles = 0;
    if (!whole || !audio_ready) return;

    const int choice = (settings_acc >> 20) & 0xF;
    const int music = ((settings_acc >> 16) & 0xF) * VOLUME_STEP;
    const int effects = ((settings_acc >> 12) & 0xF) * VOLUME_STEP;
    const uint32_t display = settings_acc & 0xFFF;
    if (choice > THEMEC_SONG || music > VOLUME_MAX || effects > VOLUME_MAX) return;

    //a change always wins; the periodic repeat is only taken over startup defaults, or by B on a disagreement
    const bool theirs_touched = flags & SETTINGS_TOUCHED;
    if (!(flags & SETTINGS_CHANGED) && !(theirs_touched && (!settings_touched || board_is_b))) return;
    if (theirs_touched) settings_touched = true;
    if (display != display_settings_packed()) display_settings_peer(display);
    if (choice == song_choice && music == song_volume && effects == sfx_volume) return;

    song_choice = choice;
    song_volume = music;
    sfx_volume = effects;
    apply_audio_settings();
}

static void sync_tick() {
    if (music_off) return;

    if (peer_silent < PEER_TIMEOUT && ++peer_silent == PEER_TIMEOUT) {
        const bool was_present = peer_present;
        forget_peer();
        if (was_present) choose_song(false);
    }

    if (!board_is_b && quiet_ticks) {
        quiet_ticks--;
        return;
    }

    broadcast_song();
}

//DMA interrupt handler: the other channel is already playing (chained),
//so re-arm the one that finished and refill its buffer
static void __not_in_flash_func(dma_audio_handler)() {
    for (int i = 0; i < 2; i++) {
        if (!dma_channel_get_irq0_status(dma_chan[i])) continue;
        dma_channel_acknowledge_irq0(dma_chan[i]);
        dma_channel_set_read_addr(dma_chan[i], audiobuffer[i], false);
        fill_audio_buffer(i);
    }

    if (song_paused != sent_paused && !music_off) send_pause();

    if (++sync_count >= SYNC_EVERY) {
        sync_count = 0;
        send_settings(false);  //even with music off, so turning it back on reaches the other console
        sync_tick();
    }
}

static void init_audio_dma() {
    init_mulaw();
    stream_start(&song, &songs[SILENCE_SONG]);
    fill_audio_buffer(0);
    fill_audio_buffer(1);

    const uint slice_num = pwm_gpio_to_slice_num(board.audio);

    dma_chan[0] = dma_claim_unused_channel(true);
    dma_chan[1] = dma_claim_unused_channel(true);

    for (int i = 0; i < 2; i++) {
        dma_channel_config c = dma_channel_get_default_config(dma_chan[i]);
        channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
        channel_config_set_read_increment(&c, true);
        channel_config_set_write_increment(&c, false);
        //one level per PWM period: the new level is latched at the next wrap
        channel_config_set_dreq(&c, pwm_get_dreq(slice_num));
        channel_config_set_chain_to(&c, dma_chan[!i]);
        dma_channel_configure(dma_chan[i], &c, &pwm_hw->slice[slice_num].cc, audiobuffer[i], BUFFER_WORDS, false);
        dma_channel_set_irq0_enabled(dma_chan[i], true);
    }

    irq_set_exclusive_handler(DMA_IRQ_0, dma_audio_handler);
    irq_set_enabled(DMA_IRQ_0, true);

    const uint32_t irq = save_and_disable_interrupts();
    dma_channel_start(dma_chan[0]);
    audio_ready = true;
    restore_interrupts(irq);
}

void init_audio() {
    init_audio_pwm();
    init_audio_dma();
}

void play_audio(int id, int is_sfx) {
    //the DMA IRQ mixes from these fields: change them all at once
    const uint32_t irq = save_and_disable_interrupts();
    if (is_sfx) {
        if (id == SILENCE_SFX) {
            for (uint32_t v = 0; v < NUM_SFX; v++) voices[v].pos = voices[v].len;
        } else if (id > 0 && id < (int)NUM_SFX) {
            stream_start(&voices[id], &sfx[id]);
        }
    } else {
        want_chosen = id == CHOSEN_SONG;
        set_want(id);
    }
    restore_interrupts(irq);
}

void settings_changed() {
    const uint32_t irq = save_and_disable_interrupts();
    settings_touched = true;
    send_settings(true);
    restore_interrupts(irq);
}

void audio_settings_changed() {
    const uint32_t irq = save_and_disable_interrupts();
    apply_audio_settings();
    settings_changed();
    restore_interrupts(irq);
}

int sound_title_ms_left() {
    const uint32_t irq = save_and_disable_interrupts();
    int ms = -1;
    if (cur_song == TITLE_SONG && !music_off && !song_paused) {
        ms = (int)((uint64_t)(song.len - song_output_pos()) * 1000 / SAMPLE_RATE);
    }
    restore_interrupts(irq);
    return ms;
}

void sound_sleep(bool asleep) {
    const uint32_t irq = save_and_disable_interrupts();
    sleeping = asleep;
    if (asleep) {
        for (uint32_t v = 0; v < NUM_SFX; v++) voices[v].pos = voices[v].len;
    }
    apply_audio_settings();
    restore_interrupts(irq);
}

void reset_audio_settings() {
    song_choice = SONG_CHOICE_DEFAULT;
    song_volume = SONG_VOLUME_DEFAULT;
    sfx_volume = SFX_VOLUME_DEFAULT;
    audio_settings_changed();
}
