#include "pico/stdlib.h"
#include "hardware/pwm.h"
#include "hardware/dma.h"
#include "hardware/clocks.h"
#include "hardware/sync.h"
#include "sound.h"
#include "audio_data.h"

#define AUDIO_PIN 36
#define SAMPLE_RATE 44100
#define BUFFER_SIZE 256
//PWM periods per sample: a carrier at 3x the sample rate (~132 kHz) is far easier to filter out,
//and noise shaping across the periods moves rounding noise out of the audible band
#define PWM_PER_SAMPLE 3
#define BUFFER_WORDS (BUFFER_SIZE * PWM_PER_SAMPLE)
//power-on ramp from 0 to the midpoint, so the speaker doesn't pop
#define RAMP_US 100000

//buffers of PWM levels, one per DMA channel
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

//G.711 mu-law byte -> 16-bit sample, built at init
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
    #if !FAST_MODE
    TRACK(THEMEB),
    TRACK(THEMEC),
    TRACK(TITLE),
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

#define NUM_SFX (sizeof(sfx) / sizeof(sfx[0]))
//one voice per sound effect: replaying an effect restarts its own voice and cuts it off,
//while different effects play over each other
static stream_t voices[NUM_SFX];

static int dma_chan[2];
static uint32_t pwm_period;
//rounding error carried to the next PWM period, in 1/65536ths of a level
static int32_t shape_err;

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
    //16-bit sample * gain = PWM level offset in 1/65536ths, same loudness as the old 8-bit (s * vol) / 200
    const int32_t song_gain = song_volume * pwm_period / 200;
    const int32_t sfx_gain = sfx_volume * pwm_period / 200;

    if (song_paused) {
        for (int i = 0; i < BUFFER_SIZE; i++) mix[i] = 0;
    } else {
        for (int i = 0; i < BUFFER_SIZE; i++) {
            mix[i] = mulaw[song.data[song.pos]] * song_gain;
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
    gpio_set_function(AUDIO_PIN, GPIO_FUNC_PWM);
    const uint slice_num = pwm_gpio_to_slice_num(AUDIO_PIN);
    const uint chan = pwm_gpio_to_channel(AUDIO_PIN);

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

//DMA interrupt handler: the other channel is already playing (chained),
//so re-arm the one that finished and refill its buffer
static void __not_in_flash_func(dma_audio_handler)() {
    for (int i = 0; i < 2; i++) {
        if (!dma_channel_get_irq0_status(dma_chan[i])) continue;
        dma_channel_acknowledge_irq0(dma_chan[i]);
        dma_channel_set_read_addr(dma_chan[i], audiobuffer[i], false);
        fill_audio_buffer(i);
    }
}

static void init_audio_dma() {
    init_mulaw();
    stream_start(&song, &songs[SILENCE_SONG]);
    fill_audio_buffer(0);
    fill_audio_buffer(1);

    const uint slice_num = pwm_gpio_to_slice_num(AUDIO_PIN);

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

    dma_channel_start(dma_chan[0]);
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
        //FAST_MODE leaves out every song after THEMEA
        if (id < 0 || id >= (int)(sizeof(songs) / sizeof(songs[0]))) id = SILENCE_SONG;
        stream_start(&song, &songs[id]);
    }
    restore_interrupts(irq);
}
