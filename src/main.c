#include <stdio.h>
#include <string.h>
#include "pico/multicore.h"
#include "hardware/watchdog.h"
#include "hardware/sync.h"
#include "pico/rand.h"
#include "main.h"
#include "display.h"
#include "input.h"
#include "tetris.h"
#include "graphics.h"
#include "sound.h"
#include "multiplayer.h"
#include "board.h"
#include "scores.h"

screen_t cur_screen;

bool initial_boot = true;

static void move_selection(int *cur_sel, int num_opts);

//held up/down repeats, stopping at the ends
static void move_menu_selection(int *cur_sel, int count) {
    if (cur_inputs.up_repeat && *cur_sel > 0) {
        (*cur_sel)--;
        play_audio(SWITCH_OPTION_SFX, true);
    }

    if (cur_inputs.down_repeat && *cur_sel < count - 1) {
        (*cur_sel)++;
        play_audio(SWITCH_OPTION_SFX, true);
    }
}

//on the title screen with no input this long, on both consoles (or one alone), then at the end of the
//title song's current play, the fade out finishing as it ends; an idle mode would go before it
#define AUTO_SLEEP_MS (60 * 1000)
#define SLEEP_FADE_MS 250
#define SLEEP_READY_MS 250
#define PEER_GONE_MS AUTO_SLEEP_MS - 25

static volatile int power_request = -1;  //from the other console, -1 for none
static volatile bool wake_request;

//sent to the other console every SLEEP_READY_MS
static volatile bool sleep_ready;
static volatile bool peer_sleep_ready;
static volatile bool peer_heard;
static volatile uint32_t peer_heard_ms;
static repeating_timer_t sleep_ready_timer;

//idle on the title screen: the demo (or sleep), which sleeps after demo_lengths_min (0 = never)
static const uint16_t demo_lengths_min[] = {10, 30, 60, 120, 240, 0};
static const char *const demo_length_names[] = {"10m", "30m", "1h", "2h", "4h", "infinite"};
#define DEMO_LENGTHS ((int)(sizeof(demo_lengths_min) / sizeof(demo_lengths_min[0])))
#define DEMO_LENGTH_DEF 5  //infinite
#define IDLE_DEMO_DEF true
#define DEMO_BRIGHTNESS 0.25f
#define DEMO_FADE_MS 400

static bool idle_demo = IDLE_DEMO_DEF;
static int demo_length = DEMO_LENGTH_DEF;
static bool demo_dimmed;  //the demo's brightness in place of the setting

static void apply_display_settings();
static void display_settings_changed();

//what a player chose, forgotten when the console sleeps: the next one starts fresh
static char last_name[NAME_LEN];  //the last a record was saved under after a game
static bool has_last_name;
static int last_mode_sel, last_mp_mode_sel;

static void forget_player() {
    has_last_name = false;
    last_mode_sel = last_mp_mode_sel = 0;
    mode_settings_reset();
    hard_drop_dir = HARD_DROP_DIR_DEF;
    clear_effect = CLEAR_EFFECT_DEF;
    show_fps = SHOW_FPS_DEF;
}

void power_peer(uint8_t ctrl) {
    if (ctrl == mp_power_wake) wake_request = true;
    else if (cur_screen == title_screen) power_request = ctrl;
}

void power_peer_sleep_ready(bool ready) {
    peer_sleep_ready = ready;
    peer_heard_ms = to_ms_since_boot(get_absolute_time());
    peer_heard = true;
}

//from a timer, so it keeps going while the main loop is busy
static bool send_sleep_ready(repeating_timer_t *timer) {
    mp_send_u8(MP_SLEEP_READY, sleep_ready);
    return true;
}

//alone, or the other console is idle on its title screen too, or asleep
static bool peer_lets_sleep() {
    //with interrupts off: a message landing between reading the clock and peer_heard_ms would make
    //the difference wrap around, which looked like the other console being gone
    const uint32_t irq = save_and_disable_interrupts();
    const bool present = peer_heard && to_ms_since_boot(get_absolute_time()) - peer_heard_ms < PEER_GONE_MS;
    const bool ready = peer_sleep_ready;
    restore_interrupts(irq);
    return !present || ready;
}

static bool any_button() {
    return raw_inputs.a || raw_inputs.b || raw_inputs.select || raw_inputs.start ||
           raw_inputs.up || raw_inputs.down || raw_inputs.left || raw_inputs.right;
}

static void restart() {
    fade(250, 0);
    scores_flush();
    watchdog_reboot(0, 0, 0);
    while (1) tight_loop_contents();
}

//black and silent until a button on either console
static void sleep_loop(int fade_ms) {
    fade(fade_ms, 0);
    sound_sleep(true);
    sleep_ready = true;
    forget_player();
    wake_request = false;
    bool released = false;  //the press that chose sleep can still be held

    while (1) {
        get_inputs();
        if (power_request == mp_power_restart) restart();
        if (!any_button()) {
            released = true;
        } else if (released) {
            mp_send_u8(MP_POWER, mp_power_wake);
            break;
        }
        if (wake_request) break;

        display_clear();
        wait_and_push_frame();
    }

    power_request = -1;
    sleep_ready = false;
    sound_sleep(false);
}

static bool demo_released;   //the controller let go since the demo started
static uint32_t demo_end_ms;  //0 for never
static bool demo_timed_out;

static bool demo_should_stop() {
    if (power_request == mp_power_restart) restart();
    if (wake_request) return true;

    if (!input_controller_pressed()) {
        demo_released = true;
    } else if (demo_released) {
        mp_send_u8(MP_POWER, mp_power_wake);
        return true;
    }

    if (demo_end_ms && (int32_t)(to_ms_since_boot(get_absolute_time()) - demo_end_ms) >= 0) {
        demo_timed_out = true;
        return true;
    }
    return false;
}

//silent and dimmed: the demo game on the left console, the logo on the right. Until a button on
//either console, or its time is up: then it sleeps.
static void demo_loop(int fade_ms) {
    fade(fade_ms, 0);
    sound_sleep(true);
    sleep_ready = true;
    forget_player();
    wake_request = false;
    demo_released = false;
    demo_timed_out = false;
    const uint32_t minutes = demo_lengths_min[demo_length];
    demo_end_ms = minutes ? to_ms_since_boot(get_absolute_time()) + minutes * 60000 : 0;
    if (minutes && !demo_end_ms) demo_end_ms = 1;
    demo_dimmed = true;
    apply_display_settings();

    if (board_is_b) {
        render_demo_title();
        fade(DEMO_FADE_MS, 1);
        while (1) {
            get_inputs();
            if (demo_should_stop()) break;
            render_demo_title();
            wait_and_push_frame();
        }
    } else {
        demo_play(demo_should_stop);
    }

    if (demo_timed_out) sleep_loop(SLEEP_FADE_MS);
    else fade(250, 0);
    demo_dimmed = false;
    apply_display_settings();

    power_request = -1;
    sleep_ready = false;
    sound_sleep(false);
}

//0 - sleep, 1 - demo, 2 - restart, 3 - idle, 4 - demo length, 5 - cancel; true if it slept or
//played the demo
static bool power_menu_loop() {
    int cur_sel = 0;

    while (1) {
        get_inputs();
        if (power_request >= 0) return false;  //the other console chose first: the title loop follows it
        move_selection(&cur_sel, 6);

        if (cur_sel == 3 && (cur_inputs.left_edge || cur_inputs.right_edge)) {
            idle_demo = !idle_demo;
            display_settings_changed();
            play_audio(SWITCH_OPTION_SFX, true);
        }

        if (cur_sel == 4 && (cur_inputs.left_edge || cur_inputs.right_edge)) {
            const int next = demo_length + (cur_inputs.right_edge ? 1 : -1);
            if (next < 0 || next >= DEMO_LENGTHS) {
                play_audio(PIECE_LOCK_SFX, true);
            } else {
                demo_length = next;
                display_settings_changed();
                play_audio(MOVE_SFX, true);
            }
        }

        if (cur_inputs.b || (cur_sel == 5 && cur_inputs.a)) {
            play_audio(SELECT_OPTION_SFX, true);
            return false;
        }

        if (cur_inputs.a && cur_sel <= 2) {
            static const mp_power_t choices[] = {mp_power_sleep, mp_power_demo, mp_power_restart};
            play_audio(SELECT_OPTION_SFX, true);
            mp_send_u8(MP_POWER, choices[cur_sel]);
            if (cur_sel == 2) restart();
            if (cur_sel == 1) demo_loop(SLEEP_FADE_MS);
            else sleep_loop(SLEEP_FADE_MS);
            return true;
        }

        render_power_menu(cur_sel, idle_demo, demo_length_names[demo_length]);
        wait_and_push_frame();
    }
}

void main_menu_loop() {
    multiplayer = false;
    mp_sync_awaiting = false;
    mp_sync_ready = false;
    mp_drain_rx();
    power_request = -1;

    int cur_sel = 0;
    int NUM_OPTS = 4;

    render_main_menu(cur_sel);

    if (initial_boot) fade(2500, 1);
    else fade(600, 1);
    initial_boot = false;

    play_audio(TITLE_SONG, false);

    uint32_t last_input_ms = to_ms_since_boot(get_absolute_time());

    while (1) {
        main_menu_loop_start:
        get_inputs();

        const uint32_t now_ms = to_ms_since_boot(get_absolute_time());
        if (any_button()) last_input_ms = now_ms;
        sleep_ready = now_ms - last_input_ms >= AUTO_SLEEP_MS;

        bool away = false, slept = false;
        if (raw_inputs.select && raw_inputs.start && raw_inputs.a && (cur_inputs.a || cur_inputs.start || cur_inputs.select)) {
            play_audio(SELECT_OPTION_SFX, true);
            slept = power_menu_loop();
            away = true;
        } else if (sleep_ready && peer_lets_sleep()) {
            //without the title song (music off, or the other console's game music), right away
            const int song_left = sound_title_ms_left();
            if (song_left < 0 || song_left <= SLEEP_FADE_MS) {
                const int fade_ms = song_left < 0 ? SLEEP_FADE_MS : song_left;
                //it may not have seen this one get ready yet
                mp_send_u8(MP_POWER, idle_demo ? mp_power_demo : mp_power_sleep);
                if (idle_demo) demo_loop(fade_ms);
                else sleep_loop(fade_ms);
                slept = away = true;
            }
        }

        if (power_request == mp_power_restart) restart();
        if (power_request == mp_power_sleep) {
            sleep_loop(SLEEP_FADE_MS);
            slept = away = true;
        }
        if (power_request == mp_power_demo) {
            demo_loop(SLEEP_FADE_MS);
            slept = away = true;
        }

        if (slept) {
            render_main_menu(cur_sel);
            fade(250, 1);
            play_audio(TITLE_SONG, false);
        }
        if (away) {
            last_input_ms = to_ms_since_boot(get_absolute_time());
            continue;  //the input that ended it (a, b or the wake press) would count here too
        }

        move_selection(&cur_sel, NUM_OPTS);

        if (cur_inputs.a) {
            break;
        }

        render_main_menu(cur_sel);
        wait_and_push_frame();
    }
    sleep_ready = false;

    if (cur_sel == 0) {
        multiplayer = false;
        cur_screen = mode_select_screen;
        play_audio(SELECT_OPTION_SFX, true);
    }

    if (cur_sel == 1) {
        mp_drain_rx();

        //detect other console
        if (!mp_handshake_blocking(MP_HANDSHAKE_TIMEOUT_US)) {
            play_audio(PIECE_LOCK_SFX, true);
            goto main_menu_loop_start;
        }

        play_audio(SELECT_OPTION_SFX, true);
        cur_screen = lobby_screen;
    }

    if (cur_sel == 2) {
        play_audio(SELECT_OPTION_SFX, true);
        cur_screen = leaderboards_screen;
    }

    if (cur_sel == 3) {
        play_audio(SELECT_OPTION_SFX, true);
        cur_screen = options_screen;
    }

    //menus keep the title song
    if (cur_screen == game_screen) play_audio(SILENCE_SONG, false);
}

//the singleplayer list's order
static const game_mode_t sp_modes[NUM_SP_MODES] = {
    MODE_CLASSIC, MODE_BLITZ, MODE_SPRINT, MODE_ZEN, MODE_SURVIVAL, MODE_CHEESE,
};

//a mode list: the modes' names then back, and the highlighted mode's description (blank on back)
static void render_mode_list(const game_mode_t *modes, int count, const mode_settings_t *settings, bool mp, int cur_sel) {
    const char *names[NUM_MODES + 1];
    for (int i = 0; i < count; i++) names[i] = mode_info[modes[i]].name;
    names[count] = "back";

    char desc[2][24] = {"", ""};
    if (cur_sel < count) mode_description(modes[cur_sel], &settings[modes[cur_sel]], mp, desc);
    render_mode_select(desc, names, count + 1, cur_sel);
}

//multiplayer lobby: the first console in hosts and picks the mode, the other waits and joins its game
#define LOBBY_SEND_MS 50
#define LOBBY_GONE_MS 200  //no message for this long: not in the lobby

static mp_lobby_t lobby_me;  //sent by a timer while open: changed with interrupts off
static volatile bool lobby_open;
static mp_lobby_t lobby_peer_msg;
static volatile bool lobby_peer_heard;
static volatile uint32_t lobby_peer_ms;
static repeating_timer_t lobby_timer;

void lobby_peer(const struct mp_lobby_s *msg) {
    lobby_peer_msg = *msg;
    lobby_peer_ms = to_ms_since_boot(get_absolute_time());
    lobby_peer_heard = true;
}

static bool send_lobby(repeating_timer_t *timer) {
    if (lobby_open) mp_send(MP_LOBBY, &lobby_me, sizeof(lobby_me));
    return true;
}

//false if the other console isn't in the lobby
static bool lobby_peer_get(mp_lobby_t *out) {
    const uint32_t irq = save_and_disable_interrupts();
    const bool here = lobby_peer_heard && to_ms_since_boot(get_absolute_time()) - lobby_peer_ms < LOBBY_GONE_MS;
    *out = lobby_peer_msg;
    restore_interrupts(irq);
    return here;
}

static void lobby_set_role(mp_lobby_role_t role) {
    const uint32_t irq = save_and_disable_interrupts();
    lobby_me.role = role;
    restore_interrupts(irq);
}

//both hosting (entered at once, or met after a disconnect): a ready host beats a choosing one, then the
//lower nonce joins
static void lobby_host_check() {
    if (!lobby_open || lobby_me.role == mp_lobby_guest) return;
    mp_lobby_t peer;
    if (!lobby_peer_get(&peer) || peer.role == mp_lobby_guest) return;
    if (peer.role > lobby_me.role || (peer.role == lobby_me.role && peer.nonce < lobby_me.nonce)) {
        lobby_set_role(mp_lobby_guest);
    }
}

//the mode's page: its options, then start and back. Returns true to start. mp: the lobby host's, left
//as if backed out of if it stops hosting
static bool mode_options_loop(game_mode_t mode, mode_settings_t *s, bool mp) {
    const int num_lengths = mode_num_lengths(mode);

    //lines (if any), then level or gravity, then battle's level timer
    int num_opts = 0, lines_opt = -1, timer_opt = -1;
    if (num_lengths) lines_opt = num_opts++;
    const int level_opt = num_opts++;
    if (mode == MODE_BATTLE) timer_opt = num_opts++;

    int cur_sel = num_opts;  //start

    while (1) {
        get_inputs();
        lobby_host_check();
        if (mp && lobby_me.role != mp_lobby_choosing) return false;
        move_menu_selection(&cur_sel, num_opts + 2);

        if (cur_sel == lines_opt && (cur_inputs.left_edge || cur_inputs.right_edge)) {
            const int next = s->length + (cur_inputs.right_edge ? 1 : -1);
            if (next < 0 || next >= num_lengths) {
                play_audio(PIECE_LOCK_SFX, true);
            } else {
                s->length = next;
                play_audio(MOVE_SFX, true);
            }
        }

        if (cur_sel == level_opt && (cur_inputs.left || cur_inputs.right)) {
            const int next = s->level + (cur_inputs.right ? 1 : -1);
            if (next < 1 || next > MAX_LEVEL) {
                play_audio(PIECE_LOCK_SFX, true);
            } else {
                s->level = next;
                play_audio(MOVE_SFX, true);
            }
        }

        if (cur_sel == timer_opt && (cur_inputs.left || cur_inputs.right)) {
            const int next = s->timer + (cur_inputs.right ? 1 : -1);
            if (next < 1 || next > LEVEL_TIMER_OFF) {
                play_audio(PIECE_LOCK_SFX, true);
            } else {
                s->timer = next;
                play_audio(MOVE_SFX, true);
            }
        }

        if (cur_inputs.b || (cur_sel == num_opts + 1 && cur_inputs.a)) {
            play_audio(SELECT_OPTION_SFX, true);
            return false;
        }

        if (cur_sel == num_opts && cur_inputs.a) {
            play_audio(SELECT_OPTION_SFX, true);
            return true;
        }

        char desc[2][24], values[3][16];
        const char *labels[3], *value_ptrs[3];
        mode_description(mode, s, mp, desc);
        if (lines_opt >= 0) {
            labels[lines_opt] = mode == MODE_CHEESE ? "rows:" : "lines:";
            snprintf(values[lines_opt], sizeof(values[lines_opt]), "%d", mode_line_goal(mode, s));
        }
        labels[level_opt] = mode == MODE_CLASSIC ? "level:" : "gravity:";
        snprintf(values[level_opt], sizeof(values[level_opt]), "%02d", s->level);
        if (timer_opt >= 0) {
            labels[timer_opt] = "gravity up\nevery:";
            if (s->timer >= LEVEL_TIMER_OFF) strcpy(values[timer_opt], "off");
            else snprintf(values[timer_opt], sizeof(values[timer_opt]), "0:%02d", s->timer);
        }
        for (int i = 0; i < num_opts; i++) value_ptrs[i] = values[i];

        render_mode_options(desc, labels, value_ptrs, num_opts, cur_sel);
        wait_and_push_frame();
    }
}

void mode_select_loop() {
    int cur_sel = last_mode_sel;

    render_mode_list(sp_modes, NUM_SP_MODES, mode_settings, false, cur_sel);
    fade(250, 1);

    while (1) {
        get_inputs();
        move_menu_selection(&cur_sel, NUM_SP_MODES + 1);

        if (cur_inputs.b || (cur_sel == NUM_SP_MODES && cur_inputs.a)) {
            play_audio(SELECT_OPTION_SFX, true);
            cur_screen = title_screen;
            break;
        }

        if (cur_inputs.a) {
            play_audio(SELECT_OPTION_SFX, true);
            const game_mode_t mode = sp_modes[cur_sel];
            if (mode_options_loop(mode, &mode_settings[mode], false)) {
                mode_setup(mode, &mode_settings[mode]);
                cur_screen = game_screen;
                break;
            }
        }

        render_mode_list(sp_modes, NUM_SP_MODES, mode_settings, false, cur_sel);
        wait_and_push_frame();
    }

    if (cur_sel < NUM_SP_MODES) last_mode_sel = cur_sel;
    if (cur_screen == game_screen) play_audio(SILENCE_SONG, false);
}

static bool lobby_faded;

//the lobby's first screen fades in
static void lobby_push() {
    if (lobby_faded) wait_and_push_frame();
    else fade(250, 1);
    lobby_faded = true;
}

//the host's mode list and options; true once a game is chosen. False if backed out of, or if it stopped
//hosting (the role says which)
static bool lobby_choose_loop() {
    int cur_sel = last_mp_mode_sel;

    while (1) {
        get_inputs();
        lobby_host_check();
        if (lobby_me.role != mp_lobby_choosing) return false;
        move_menu_selection(&cur_sel, NUM_MP_MODES + 1);
        if (cur_sel < NUM_MP_MODES) last_mp_mode_sel = cur_sel;

        if (cur_inputs.b || (cur_sel == NUM_MP_MODES && cur_inputs.a)) {
            play_audio(SELECT_OPTION_SFX, true);
            return false;
        }

        if (cur_inputs.a) {
            const game_mode_t mode = mp_modes[cur_sel];
            mode_settings_t *s = &mp_mode_settings[mode];
            play_audio(SELECT_OPTION_SFX, true);
            if (mode_options_loop(mode, s, true)) {
                mode_setup(mode, s);
                const uint32_t irq = save_and_disable_interrupts();
                lobby_me.mode = mode;
                lobby_me.level = s->level;
                lobby_me.length = s->length;
                lobby_me.timer = s->timer;
                lobby_me.role = mp_lobby_ready;
                restore_interrupts(irq);
                return true;
            }
            if (lobby_me.role != mp_lobby_choosing) return false;
        }

        render_mode_list(mp_modes, NUM_MP_MODES, mp_mode_settings, true, cur_sel);
        lobby_push();
    }
}

//the host's choice, as a guest plays it; false if it isn't a multiplayer mode
static bool lobby_apply(const mp_lobby_t *m) {
    for (int i = 0; i < NUM_MP_MODES; i++) {
        if (mp_modes[i] != m->mode) continue;
        const int num_lengths = mode_num_lengths(m->mode);
        if ((num_lengths && m->length >= num_lengths) || m->level < 1 || m->level > MAX_LEVEL ||
            m->timer > LEVEL_TIMER_OFF) return false;
        const mode_settings_t s = {m->level, num_lengths ? m->length : 0, m->timer};
        mode_setup(m->mode, &s);
        return true;
    }
    return false;
}

void lobby_loop() {
    multiplayer = false;
    mp_sync_awaiting = false;
    mp_sync_ready = false;

    //a guest until a host is heard, or for long enough that there's none
    uint32_t irq = save_and_disable_interrupts();
    lobby_me = (mp_lobby_t){.role = mp_lobby_guest, .nonce = get_rand_32()};
    lobby_peer_heard = false;
    restore_interrupts(irq);
    lobby_open = true;
    lobby_faded = false;

    uint32_t host_seen_ms = to_ms_since_boot(get_absolute_time());
    bool start = false;

    while (1) {
        get_inputs();
        lobby_host_check();
        const uint32_t now_ms = to_ms_since_boot(get_absolute_time());
        mp_lobby_t peer;
        const bool here = lobby_peer_get(&peer);

        if (lobby_me.role == mp_lobby_guest) {
            if (here && peer.role != mp_lobby_guest) {
                host_seen_ms = now_ms;
            } else if (now_ms - host_seen_ms >= LOBBY_GONE_MS) {
                mp_sync_awaiting = false;
                lobby_set_role(mp_lobby_choosing);
                continue;
            }

            //the host has chosen: play its game
            if (here && peer.role == mp_lobby_ready) {
                if (!mp_sync_awaiting && lobby_apply(&peer)) {
                    mp_sync_ready = false;
                    mp_sync_awaiting = true;
                }
                if (mp_sync_awaiting) mp_send_u8(MP_PING, mp_ping_sync);
            } else {
                mp_sync_awaiting = false;  //it went back to its choice
            }
        } else if (lobby_me.role == mp_lobby_choosing) {
            if (!lobby_choose_loop() && lobby_me.role == mp_lobby_choosing) break;  //backed out
            continue;
        } else if (here && peer.role == mp_lobby_guest) {
            if (!mp_sync_awaiting) {
                mp_sync_ready = false;
                mp_sync_awaiting = true;
            }
            mp_send_u8(MP_PING, mp_ping_sync);
        } else {
            mp_sync_awaiting = false;  //the guest left
        }

        if (mp_sync_awaiting && mp_sync_ready) {
            start = true;
            break;
        }

        //dark before a host is heard, and for a late joiner until the game starts
        if (lobby_me.role == mp_lobby_guest && !lobby_faded && (mp_sync_awaiting || !(here && peer.role != mp_lobby_guest))) {
            wait_and_push_frame();
            continue;
        }

        if (cur_inputs.a || cur_inputs.b) {
            play_audio(SELECT_OPTION_SFX, true);
            mp_sync_awaiting = false;
            if (lobby_me.role == mp_lobby_guest) break;
            lobby_set_role(mp_lobby_choosing);  //the host goes back to its choice
            continue;
        }

        //both here and syncing: the last screen stays until the game starts
        if (!mp_sync_awaiting) {
            if (lobby_me.role == mp_lobby_guest) render_lobby_wait("for host to", "pick a mode");
            else render_lobby_wait("for player 2", "to join");
        }
        lobby_push();
    }

    lobby_open = false;
    mp_sync_awaiting = false;
    mp_sync_ready = false;

    if (start) {
        multiplayer = true;
        cur_screen = game_screen;
        play_audio(SILENCE_SONG, false);
    } else {
        cur_screen = title_screen;
    }
}

static void admin_loop();

//the table can change while it's shown (scores from the other console): no blank space below the last
static int clamp_scores_top(board_t board, int top) {
    const int count = num_high_scores[board];
    if (top > count) top = count;
    while (top > 0 && high_scores_fit(board, top - 1) == count - top + 1) top--;
    return top;
}

//held up/down repeats, stopping at the ends; a new press at an end wraps around
static void move_list_selection(int *cur_sel, int count) {
    if (cur_inputs.up_repeat) {
        if (*cur_sel > 0) (*cur_sel)--;
        else if (cur_inputs.up) *cur_sel = count - 1;
        else return;
        play_audio(SWITCH_OPTION_SFX, true);
    }

    if (cur_inputs.down_repeat) {
        if (*cur_sel < count - 1) (*cur_sel)++;
        else if (cur_inputs.down) *cur_sel = 0;
        else return;
        play_audio(SWITCH_OPTION_SFX, true);
    }
}

static bool admin_combo() {
    return raw_inputs.select && raw_inputs.start && raw_inputs.a && (cur_inputs.a || cur_inputs.start || cur_inputs.select);
}

//the modes with leaderboards
static const game_mode_t ranked_modes[] = {MODE_CLASSIC, MODE_BLITZ, MODE_SPRINT, MODE_SURVIVAL, MODE_CHEESE};
#define NUM_RANKED_MODES ((int)count_of(ranked_modes))

//the mode's board for each of its line counts; left and right switch between them.
//Returns true if the admin panel was opened, which leaves the leaderboards.
static bool board_table_loop(game_mode_t mode) {
    const int pages = mode_num_lengths(mode) ? mode_num_lengths(mode) : 1;
    int page = mode_num_lengths(mode) ? mode_settings[mode].length : 0;
    int top = 0;

    while (1) {
        get_inputs();
        const board_t board = mode_info[mode].board + page;
        top = clamp_scores_top(board, top);

        if (admin_combo()) return true;

        if ((cur_inputs.left_edge || cur_inputs.right_edge) && pages > 1) {
            const int next = page + (cur_inputs.right_edge ? 1 : -1);
            if (next < 0 || next >= pages) {
                play_audio(PIECE_LOCK_SFX, true);
            } else {
                page = next;
                top = 0;
                play_audio(SWITCH_OPTION_SFX, true);
            }
        }

        if (cur_inputs.up_scroll && top > 0) {
            top--;
            play_audio(SWITCH_OPTION_SFX, true);
        }

        if (cur_inputs.down_scroll && top + high_scores_fit(board, top) < num_high_scores[board]) {
            top++;
            play_audio(SWITCH_OPTION_SFX, true);
        }

        if (cur_inputs.b) {
            play_audio(SELECT_OPTION_SFX, true);
            return false;
        }

        render_high_scores(board, top, -1, page > 0, page < pages - 1);
        wait_and_push_frame();
    }
}

void leaderboards_loop() {
    const char *names[NUM_RANKED_MODES];
    for (int i = 0; i < NUM_RANKED_MODES; i++) names[i] = mode_info[ranked_modes[i]].name;
    int cur_sel = 0;

    render_list("leaderboards", names, NUM_RANKED_MODES, cur_sel);
    fade(250, 1);

    play_audio(TITLE_SONG, false);

    while (1) {
        get_inputs();

        bool admin = admin_combo();
        if (!admin) {
            move_list_selection(&cur_sel, NUM_RANKED_MODES);

            if (cur_inputs.b) {
                play_audio(SELECT_OPTION_SFX, true);
                break;
            }

            if (cur_inputs.a) {
                play_audio(SELECT_OPTION_SFX, true);
                admin = board_table_loop(ranked_modes[cur_sel]);
            }
        }

        if (admin) {
            admin_loop();
            continue;  //its last input (b) would count here too
        }

        render_list("leaderboards", names, NUM_RANKED_MODES, cur_sel);
        wait_and_push_frame();
    }

    cur_screen = title_screen;
}


//brightness in percent of the default
static const uint16_t brightness_levels[] = {25, 35, 45, 55, 65, 75, 85, 100, 141, 200, 250};
#define BRIGHTNESS_LEVELS ((int)(sizeof(brightness_levels) / sizeof(brightness_levels[0])))
#define BRIGHTNESS_LEVEL_DEF 1  //35%
//refresh rates offered below the fastest the brightness allows
static const uint16_t refresh_rates[] = {30, 60, 120, 144, 240, 360, 480};
#define REFRESH_RATES ((int)(sizeof(refresh_rates) / sizeof(refresh_rates[0])))
#define BIT_DEPTH_MIN 6
#define BIT_DEPTH_DEF DISPLAY_MAX_BITS
//motion test speed: px/s of the fastest row
#define TEST_SPEED 240
//test speed option, replaced by bit depth
// static const uint16_t test_speeds[] = {15, 30, 60, 120, 240, 480, 960};
// #define TEST_SPEEDS ((int)(sizeof(test_speeds) / sizeof(test_speeds[0])))
// #define TEST_SPEED_DEF 4  //240 px/s

static int brightness_level = BRIGHTNESS_LEVEL_DEF;
static int bit_depth = BIT_DEPTH_DEF;
// static int test_speed = TEST_SPEED_DEF;
static uint32_t refresh_setting = 0;  //0 = the fastest the brightness and bit depth allow
static uint32_t max_refresh_hz;  //for the current brightness and bit depth, updated when they change

static float brightness_value() {
    return brightness_levels[brightness_level] / 100.0f;
}

static void reset_game_options() {
    hard_drop_dir = HARD_DROP_DIR_DEF;
    clear_effect = CLEAR_EFFECT_DEF;
    show_fps = SHOW_FPS_DEF;
}

//refresh depends on brightness and bit depth: a fixed rate above the new limit becomes the limit
static void apply_display_settings() {
    max_refresh_hz = display_max_refresh(brightness_value(), bit_depth);
    if (refresh_setting >= max_refresh_hz) refresh_setting = 0;
    display_configure(demo_dimmed ? DEMO_BRIGHTNESS : brightness_value(), refresh_setting, bit_depth);
}

//from the other console, applied by the main loop; -1 = none
static volatile int32_t peer_display = -1;

uint32_t display_settings_packed() {
    uint32_t refresh = 0;
    for (int i = 0; i < REFRESH_RATES; i++) {
        if (refresh_rates[i] == refresh_setting) refresh = i + 1;
    }
    return (!idle_demo << 15) | (demo_length << 12) | (brightness_level << 8) | (refresh << 4) | (bit_depth - BIT_DEPTH_MIN);
}

void display_settings_peer(uint32_t packed) {
    peer_display = packed;
}

void display_settings_tick() {
    const int32_t packed = peer_display;
    if (packed < 0) return;
    peer_display = -1;

    const bool demo = !((packed >> 15) & 1);
    const int length = (packed >> 12) & 0x7;
    const int level = (packed >> 8) & 0xF;
    const int refresh = (packed >> 4) & 0xF;
    const int bits = (packed & 0xF) + BIT_DEPTH_MIN;
    if (length >= DEMO_LENGTHS || level >= BRIGHTNESS_LEVELS || refresh > REFRESH_RATES || bits > DISPLAY_MAX_BITS) return;

    idle_demo = demo;
    demo_length = length;
    brightness_level = level;
    refresh_setting = refresh ? refresh_rates[refresh - 1] : 0;
    bit_depth = bits;
    apply_display_settings();
}

static void display_settings_changed() {
    peer_display = -1;
    settings_changed();
}

static void reset_display_options() {
    brightness_level = BRIGHTNESS_LEVEL_DEF;
    refresh_setting = 0;
    bit_depth = BIT_DEPTH_DEF;
    // test_speed = TEST_SPEED_DEF;
    // display_reset_min_pulse();
    apply_display_settings();
    display_settings_changed();
}

static void move_selection(int *cur_sel, int num_opts) {
    if (cur_inputs.up) {
        *cur_sel = (*cur_sel - 1 + num_opts) % num_opts;
        play_audio(SWITCH_OPTION_SFX, true);
    }

    if (cur_inputs.down) {
        *cur_sel = (*cur_sel + 1 + num_opts) % num_opts;
        play_audio(SWITCH_OPTION_SFX, true);
    }
}

//display page: 0 - brightness, 1 - refresh rate, 2 - bit depth, 3 - back, 4 - reset
//returns true to go back to the main options page
static bool display_options_input(int *cur_sel) {
    move_menu_selection(cur_sel, 5);

    if (*cur_sel == 0 && (cur_inputs.left_edge || cur_inputs.right_edge)) {
        int next = brightness_level + (cur_inputs.right_edge ? 1 : -1);
        if (next < 0 || next >= BRIGHTNESS_LEVELS) {
            play_audio(PIECE_LOCK_SFX, true);
        } else {
            brightness_level = next;
            apply_display_settings();
            display_settings_changed();
            play_audio(MOVE_SFX, true);
        }
    }

    if (*cur_sel == 1 && (cur_inputs.left_edge || cur_inputs.right_edge)) {
        const uint32_t max_hz = max_refresh_hz;
        const uint32_t cur = refresh_setting ? refresh_setting : max_hz;
        uint32_t next = refresh_setting;

        if (cur_inputs.right_edge && refresh_setting) {
            next = 0;
            for (int i = 0; i < REFRESH_RATES; i++) {
                if (refresh_rates[i] > cur) {
                    if (refresh_rates[i] < max_hz) next = refresh_rates[i];
                    break;
                }
            }
        }

        if (cur_inputs.left_edge) {
            for (int i = REFRESH_RATES - 1; i >= 0; i--) {
                if (refresh_rates[i] < cur) {
                    next = refresh_rates[i];
                    break;
                }
            }
        }

        if (next == refresh_setting) {
            play_audio(PIECE_LOCK_SFX, true);
        } else {
            refresh_setting = next;
            display_configure(brightness_value(), refresh_setting, bit_depth);
            display_settings_changed();
            play_audio(MOVE_SFX, true);
        }
    }

    if (*cur_sel == 2 && (cur_inputs.left_edge || cur_inputs.right_edge)) {
        int next = bit_depth + (cur_inputs.right_edge ? 1 : -1);
        if (next < BIT_DEPTH_MIN || next > DISPLAY_MAX_BITS) {
            play_audio(PIECE_LOCK_SFX, true);
        } else {
            bit_depth = next;
            apply_display_settings();
            display_settings_changed();
            play_audio(MOVE_SFX, true);
        }
    }

    //test speed adjustment, replaced by bit depth (speed stays at TEST_SPEED)
    // if (*cur_sel == 2 && (cur_inputs.left_edge || cur_inputs.right_edge)) {
    //     int next = test_speed + (cur_inputs.right_edge ? 1 : -1);
    //     if (next < 0 || next >= TEST_SPEEDS) {
    //         play_audio(PIECE_LOCK_SFX, true);
    //     } else {
    //         test_speed = next;
    //         play_audio(MOVE_SFX, true);
    //     }
    // }

    //minimum pulse adjustment, replaced by the test speed (pulse stays at LSB_MIN_NS)
    //held left/right repeats, one clock cycle per step
    // if (*cur_sel == 2 && (cur_inputs.left || cur_inputs.right)) {
    //     if (display_step_min_pulse(cur_inputs.right ? 1 : -1)) {
    //         apply_display_settings();
    //         play_audio(MOVE_SFX, true);
    //     } else {
    //         play_audio(PIECE_LOCK_SFX, true);
    //     }
    // }

    if (*cur_sel == 4 && cur_inputs.a) {
        reset_display_options();
        play_audio(SELECT_OPTION_SFX, true);
    }

    if ((*cur_sel == 3 && cur_inputs.a) || cur_inputs.b) {
        play_audio(SELECT_OPTION_SFX, true);
        return true;
    }

    return false;
}
//game page: 0 - hard drop dir, 1 - line clear effect, 2 - fps counter, 3 - back, 4 - reset
//returns true to go back to the options menu
static bool game_options_input(int *cur_sel) {
    move_menu_selection(cur_sel, 5);
    const int sel = *cur_sel;

    if (sel == 0 && (cur_inputs.left_edge || cur_inputs.right_edge)) {
        hard_drop_dir = !hard_drop_dir;
        play_audio(SWITCH_OPTION_SFX, true);
    }

    if (sel == 1 && (cur_inputs.left_edge || cur_inputs.right_edge)) {
        clear_effect = !clear_effect;
        play_audio(SWITCH_OPTION_SFX, true);
    }

    if (sel == 2 && (cur_inputs.left_edge || cur_inputs.right_edge)) {
        show_fps = (show_fps + (cur_inputs.right_edge ? 1 : SHOW_FPS_MODES - 1)) % SHOW_FPS_MODES;
        play_audio(SWITCH_OPTION_SFX, true);
    }

    if (sel == 4 && cur_inputs.a) {
        reset_game_options();
        play_audio(SELECT_OPTION_SFX, true);
    }

    //go back
    if ((sel == 3 && cur_inputs.a) || cur_inputs.b) {
        play_audio(SELECT_OPTION_SFX, true);
        return true;
    }

    return false;
}

static bool step_volume(int *volume) {
    const int next = *volume + (cur_inputs.right_edge ? VOLUME_STEP : -VOLUME_STEP);
    if (next < 0 || next > VOLUME_MAX) return false;
    *volume = next;
    return true;
}

//audio page: 0 - music (song choice), 1 - music volume, 2 - sfx volume, 3 - back, 4 - reset
//returns true to go back to the options menu
static bool audio_options_input(int *cur_sel) {
    move_menu_selection(cur_sel, 5);
    const int sel = *cur_sel;

    if (cur_inputs.left_edge || cur_inputs.right_edge) {
        if (sel == 0) {
            if (cur_inputs.left_edge) song_choice = (song_choice + LAST_THEME_SONG) % (LAST_THEME_SONG + 1);
            if (cur_inputs.right_edge) song_choice = (song_choice + 1) % (LAST_THEME_SONG + 1);
            audio_settings_changed();
        }

        if (sel == 1) {
            if (step_volume(&song_volume)) audio_settings_changed();
            else play_audio(PIECE_LOCK_SFX, true);
        }

        if (sel == 2) {
            if (step_volume(&sfx_volume)) {
                audio_settings_changed();
                play_audio(MOVE_SFX, true);  //at the new volume
            } else {
                play_audio(PIECE_LOCK_SFX, true);
            }
        }
    }

    if (sel == 4 && cur_inputs.a) {
        reset_audio_settings();
        play_audio(SELECT_OPTION_SFX, true);
    }

    if ((sel == 3 && cur_inputs.a) || cur_inputs.b) {
        play_audio(SELECT_OPTION_SFX, true);
        return true;
    }

    return false;
}

typedef enum {
    options_menu,
    game_options,
    audio_options,
    display_options,
} options_page_t;

#define OPTIONS_MENU_ITEMS 4

void options_loop() {
    options_page_t page = options_menu;
    int cur_sel = 0;
    max_refresh_hz = display_max_refresh(brightness_value(), bit_depth);

    render_options_menu(cur_sel);
    fade(250, 1);

    play_audio(TITLE_SONG, false);

    while (1) {
        const options_page_t prev_page = page;
        get_inputs();

        if (page == options_menu) {
            move_menu_selection(&cur_sel, OPTIONS_MENU_ITEMS);
            if (cur_inputs.b || (cur_sel == 3 && cur_inputs.a)) {
                play_audio(SELECT_OPTION_SFX, true);
                break;
            }
            if (cur_inputs.a) {
                page = cur_sel == 0 ? game_options : cur_sel == 1 ? audio_options : display_options;
                cur_sel = 0;
                play_audio(SELECT_OPTION_SFX, true);
            }
        } else {
            bool back = false;
            if (page == game_options) back = game_options_input(&cur_sel);
            if (page == audio_options) back = audio_options_input(&cur_sel);
            if (page == display_options) back = display_options_input(&cur_sel);
            if (back) {
                cur_sel = page == game_options ? 0 : page == audio_options ? 1 : 2;
                page = options_menu;
            }
        }

        if ((page == audio_options) != (prev_page == audio_options)) {
            play_audio(page == audio_options ? PREVIEW_SONG : TITLE_SONG, false);
        }

        switch (page) {
            case options_menu:
                render_options_menu(cur_sel);
                break;
            case game_options:
                render_game_options(cur_sel);
                break;
            case audio_options:
                render_audio_options(cur_sel);
                break;
            case display_options:
                render_display_options(cur_sel, brightness_levels[brightness_level],
                                       refresh_setting ? refresh_setting : max_refresh_hz,
                                       bit_depth, TEST_SPEED);
                break;
        }
        wait_and_push_frame();
    }

    cur_screen = title_screen;
}
#define PASSWORD "ACV3"
#define PASSWORD_LEN 4

//true if the password was right
static bool password_loop() {
    char code[PASSWORD_LEN];
    memset(code, ' ', PASSWORD_LEN);
    int cursor = 0;

    while (1) {
        get_inputs();
        if (scores_admin_contested()) return false;

        if (cur_inputs.up_repeat || cur_inputs.down_repeat) {
            code[cursor] = name_char_step(code[cursor], cur_inputs.up_repeat ? 1 : -1);
            play_audio(SWITCH_OPTION_SFX, true);
        }

        if (cur_inputs.a) {
            if (cursor < PASSWORD_LEN - 1) {
                cursor++;
                play_audio(MOVE_SFX, true);
            } else {
                const bool right = !memcmp(code, PASSWORD, PASSWORD_LEN);
                play_audio(right ? SELECT_OPTION_SFX : PIECE_LOCK_SFX, true);
                return right;
            }
        } else if (cur_inputs.b) {
            play_audio(MOVE_SFX, true);
            if (cursor == 0) return false;
            cursor--;
        }

        render_code_entry("password", code, PASSWORD_LEN, cursor, NULL);
        wait_and_push_frame();
    }
}

static bool admin_confirm(const char *line1, const char *line2, bool line1_red) {
    int cur_sel = 1;

    while (1) {
        get_inputs();
        if (scores_admin_contested()) return false;
        move_selection(&cur_sel, 2);

        if (cur_inputs.b) {
            play_audio(SELECT_OPTION_SFX, true);
            return false;
        }

        if (cur_inputs.a) {
            play_audio(SELECT_OPTION_SFX, true);
            if (cur_sel == 1) return false;
            //the flash rewrite stalls the display: leave it dark rather than frozen mid-scan
            display_clear();
            wait_and_push_frame();
            return true;
        }

        render_admin_confirm(line1, line2, line1_red, cur_sel);
        wait_and_push_frame();
    }
}

//a board from a list (only those with scores, or all); BOARD_NONE when backed out of or none are left
static board_t pick_board_loop(const char *title, bool with_scores, int *cur_sel) {
    while (1) {
        get_inputs();
        if (scores_admin_contested()) return BOARD_NONE;

        //the list can change while it's shown (scores from the other console)
        board_t boards[NUM_BOARDS];
        const char *names[NUM_BOARDS];
        int n = 0;
        for (int b = 0; b < NUM_BOARDS; b++) {
            if (with_scores && !num_high_scores[b]) continue;
            names[n] = board_info[b].name;
            boards[n++] = b;
        }
        if (!n) return BOARD_NONE;
        if (*cur_sel >= n) *cur_sel = n - 1;
        move_list_selection(cur_sel, n);

        if (cur_inputs.b) {
            play_audio(SELECT_OPTION_SFX, true);
            return BOARD_NONE;
        }

        if (cur_inputs.a) {
            play_audio(SELECT_OPTION_SFX, true);
            return boards[*cur_sel];
        }

        render_list(title, names, n, *cur_sel);
        wait_and_push_frame();
    }
}

//returns once backed out of, or the board is empty
static void remove_score_loop(board_t board) {
    int sel = 0, top = 0;

    while (1) {
        get_inputs();
        if (scores_admin_contested()) return;
        const int count = num_high_scores[board];
        if (!count) return;
        if (sel >= count) sel = count - 1;

        if (cur_inputs.up_scroll && sel > 0) {
            sel--;
            play_audio(SWITCH_OPTION_SFX, true);
        }

        if (cur_inputs.down_scroll && sel < count - 1) {
            sel++;
            play_audio(SWITCH_OPTION_SFX, true);
        }

        if (cur_inputs.b) {
            play_audio(SELECT_OPTION_SFX, true);
            return;
        }

        if (cur_inputs.a) {
            play_audio(SELECT_OPTION_SFX, true);
            char name[NAME_LEN + 1], question[NAME_LEN + 2];
            name_text(high_scores[board][sel].name, name);
            snprintf(question, sizeof(question), "%s?", name);
            if (admin_confirm("remove", question, false)) scores_remove(board, sel);
            continue;
        }

        top = clamp_scores_top(board, top);
        if (sel < top) top = sel;
        while (sel >= top + high_scores_fit(board, top)) top++;

        render_high_scores(board, top, sel, false, false);
        wait_and_push_frame();
    }
}

static bool name_entry_loop(board_t board, uint32_t value, int *saved_place, bool after_game);

#define SCORE_DIGITS 7
#define TIME_DIGITS 6  //minutes, seconds, hundredths

//the score's or time's digits, then its name
static void add_score_loop(board_t board) {
    const bool timed = board_info[board].timed;
    const int len = timed ? TIME_DIGITS : SCORE_DIGITS;
    char digits[SCORE_DIGITS];
    memset(digits, '0', sizeof(digits));
    int cursor = 0;

    while (1) {
        get_inputs();
        if (scores_admin_contested()) return;

        if (cur_inputs.up_repeat || cur_inputs.down_repeat) {
            const int d = digits[cursor] - '0' + (cur_inputs.up_repeat ? 1 : -1);
            digits[cursor] = '0' + (d + 10) % 10;
            play_audio(SWITCH_OPTION_SFX, true);
        }

        if (cur_inputs.a) {
            if (cursor < len - 1) {
                cursor++;
                play_audio(MOVE_SFX, true);
            } else {
                uint32_t value = 0;
                for (int i = 0; i < len; i++) value = value * 10 + (digits[i] - '0');
                if (timed) value = (value / 10000 * 60 + value / 100 % 100) * 1000 + value % 100 * 10;
                play_audio(SELECT_OPTION_SFX, true);
                int place;
                if (name_entry_loop(board, value, &place, false)) return;
            }
        } else if (cur_inputs.b) {
            play_audio(MOVE_SFX, true);
            if (cursor == 0) return;
            cursor--;
        }

        if (timed) render_code_entry("add time", digits, len, cursor, " : .  ");
        else render_code_entry("add score", digits, len, cursor, NULL);
        wait_and_push_frame();
    }
}

//admin panel > option > board, back to the boards after each, and to the panel once none are left
static void admin_boards_loop(int option) {
    static const char *const titles[] = {"reset", "remove", "add"};
    int sel = 0;

    while (1) {
        const board_t board = pick_board_loop(titles[option], option != 2, &sel);
        if (board == BOARD_NONE) return;

        if (option == 0) {
            char question[16];
            snprintf(question, sizeof(question), "%s?", board_info[board].name);
            if (admin_confirm("reset", question, true)) scores_reset(board);
        } else if (option == 1) {
            remove_score_loop(board);
        } else {
            add_score_loop(board);
        }
        if (scores_admin_contested()) return;
    }
}

static void admin_menu_loop() {
    if (!password_loop()) return;

    int cur_sel = 0;  //0 - reset scores, 1 - remove score, 2 - add score, 3 - back

    while (1) {
        get_inputs();
        if (scores_admin_contested()) return;
        move_menu_selection(&cur_sel, 4);

        if (cur_inputs.b || (cur_sel == 3 && cur_inputs.a)) {
            play_audio(SELECT_OPTION_SFX, true);
            return;
        }

        if (cur_inputs.a) {
            play_audio(SELECT_OPTION_SFX, true);
            admin_boards_loop(cur_sel);
        }

        render_admin_menu(cur_sel);
        wait_and_push_frame();
    }
}

//select + start + a anywhere in the leaderboards
static void admin_loop() {
    if (!scores_admin_begin()) {
        play_audio(PIECE_LOCK_SFX, true);
        return;
    }

    play_audio(SELECT_OPTION_SFX, true);
    admin_menu_loop();
    if (scores_admin_contested()) play_audio(PIECE_LOCK_SFX, true);
    scores_admin_end();
}

static bool name_is_blank(const char name[NAME_LEN]) {
    for (int i = 0; i < NAME_LEN; i++) {
        if (name[i] != ' ') return false;
    }
    return true;
}

//0 - save under the last name, 1 - type a new one, -1 - back
static int name_reuse_loop() {
    char text[NAME_LEN + 2];
    name_text(last_name, text);
    strcat(text, "?");
    int cur_sel = 0;

    while (1) {
        get_inputs();
        move_selection(&cur_sel, 2);

        if (cur_inputs.b) {
            play_audio(MOVE_SFX, true);
            return -1;
        }

        if (cur_inputs.a) {
            play_audio(SELECT_OPTION_SFX, true);
            return cur_sel;
        }

        render_name_reuse(text, cur_sel);
        wait_and_push_frame();
    }
}

//true once the score is saved, false if backed out of the first letter. after_game: offers the last
//name and remembers the one saved
static bool name_entry_loop(board_t board, uint32_t value, int *saved_place, bool after_game) {
    char value_text[16];
    format_board_value(board, value, value_text, sizeof(value_text));

    if (after_game && has_last_name) {
        const int choice = name_reuse_loop();
        if (choice < 0) return false;
        if (choice == 0) {
            *saved_place = scores_save(board, last_name, value);
            return true;
        }
    }

    char name[NAME_LEN];
    memset(name, ' ', NAME_LEN);
    int cursor = 0;
    int popup_sel = -1;  //-1 while editing, 0 - save, 1 - cancel
    bool rude = false;

    //dev shortcut, select + start + b: ANDREI, then AMY, then back to what was typed
    static const struct { char name[NAME_LEN + 1]; int last; } dev_names[] = {{"ANDREI", 5}, {"AMY   ", 2}};
    int dev_fill = 0;
    char typed[NAME_LEN];
    int typed_cursor = 0;

    while (1) {
        get_inputs();

        if (raw_inputs.select && raw_inputs.start && raw_inputs.b && (cur_inputs.b || cur_inputs.start || cur_inputs.select)) {
            if (dev_fill == 0) {
                memcpy(typed, name, NAME_LEN);
                typed_cursor = cursor;
            }
            dev_fill = (dev_fill + 1) % 3;
            if (dev_fill) {
                memcpy(name, dev_names[dev_fill - 1].name, NAME_LEN);
                cursor = dev_names[dev_fill - 1].last;
            } else {
                memcpy(name, typed, NAME_LEN);
                cursor = typed_cursor;
            }
            popup_sel = -1;
            rude = false;
            play_audio(SWITCH_OPTION_SFX, true);
        } else if (popup_sel >= 0) {
            if (cur_inputs.up || cur_inputs.down) {
                popup_sel = !popup_sel;
                play_audio(SWITCH_OPTION_SFX, true);
            }

            if (cur_inputs.b || (popup_sel == 1 && cur_inputs.a)) {
                popup_sel = -1;
                play_audio(SELECT_OPTION_SFX, true);
            } else if (cur_inputs.a) {
                if (name_is_blank(name) || name_is_rude(name)) {
                    rude = !name_is_blank(name);
                    popup_sel = -1;
                    play_audio(PIECE_LOCK_SFX, true);
                } else {
                    *saved_place = scores_save(board, name, value);
                    if (after_game) {
                        memcpy(last_name, name, NAME_LEN);
                        has_last_name = true;
                    }
                    play_audio(SELECT_OPTION_SFX, true);
                    return true;
                }
            }
        } else {
            if (cur_inputs.up_repeat || cur_inputs.down_repeat) {
                name[cursor] = name_char_step(name[cursor], cur_inputs.up_repeat ? 1 : -1);
                rude = false;
                play_audio(SWITCH_OPTION_SFX, true);
            }

            if (cur_inputs.a) {
                if (cursor < NAME_LEN - 1) cursor++;
                else popup_sel = 0;
                play_audio(MOVE_SFX, true);
            } else if (cur_inputs.b) {
                play_audio(MOVE_SFX, true);
                if (cursor == 0) return false;
                cursor--;
            }
        }

        render_name_entry(name, cursor, popup_sel, rude, value_text);
        wait_and_push_frame();
    }
}

//leaving a new record unsaved; true if the player confirms
static bool record_confirm_loop(bool quitting) {
    int cur_sel = 1;

    while (1) {
        get_inputs();
        move_selection(&cur_sel, 2);

        if (cur_inputs.b) {
            play_audio(SELECT_OPTION_SFX, true);
            return false;
        }

        if (cur_inputs.a) {
            play_audio(SELECT_OPTION_SFX, true);
            return cur_sel == 0;
        }

        render_record_confirm(cur_sel, quitting);
        wait_and_push_frame();
    }
}

//the board the last game counts on and its score or time; BOARD_NONE if it doesn't count
static board_t run_board(uint32_t *value) {
    switch (cur_mode) {
        case MODE_SPRINT:
        case MODE_CHEESE:
            if (game_over != -1) return BOARD_NONE;  //topped out before the goal
            *value = final_time_ms;
            break;
        case MODE_SURVIVAL:
            *value = final_time_ms;
            break;
        default:
            *value = score;
            break;
    }
    return mode_board(cur_mode);
}

void game_over_loop() {
    int cur_sel = 0;
    bool quit = false;

    bool game_was_mp = multiplayer;
    multiplayer = false;

    uint32_t gameover_start_time = to_ms_since_boot(get_absolute_time());

    uint32_t value = 0;
    const board_t board = game_was_mp ? BOARD_NONE : run_board(&value);

    //sp: 0 - play again, 1 - save score (only with a place), last - quit
    //mp: 0 - rematch, 1 - quit
    bool saved = false;
    int saved_place = -1;
    int place = scores_place(board, value);

    render_game_over(cur_sel, false, game_was_mp, place, saved);
    fade(250, 1);

    play_audio(ENDING_SONG, false);

    while (1) {
        game_over_loop_start:
        get_inputs();

        //scores from the other console can move this one's place
        place = saved ? saved_place : scores_place(board, value);
        const int num_opts = place >= 0 ? 3 : 2;
        const bool unsaved_record = place == 0 && !saved;
        if (cur_sel >= num_opts) cur_sel = num_opts - 1;

        //an unsaved new record never times out
        if (!unsaved_record && to_ms_since_boot(get_absolute_time()) - gameover_start_time > 60000) {
            quit = true;
            break;
        }

        if (cur_inputs.up || cur_inputs.down) {
            do {
                cur_sel = (cur_sel + (cur_inputs.up ? num_opts - 1 : 1)) % num_opts;
            } while (saved && num_opts == 3 && cur_sel == 1);
            play_audio(SWITCH_OPTION_SFX, true);
        }

        quit = cur_sel == num_opts - 1;

        if (cur_inputs.a) {
            if (num_opts == 3 && cur_sel == 1) {
                if (saved) continue;
                play_audio(SELECT_OPTION_SFX, true);
                saved = name_entry_loop(board, value, &saved_place, true);
                if (saved) cur_sel = 0;  //off the save row, which can't be picked again
                gameover_start_time = to_ms_since_boot(get_absolute_time());
            } else if (!unsaved_record) {
                break;
            } else {
                play_audio(SELECT_OPTION_SFX, true);
                if (record_confirm_loop(quit)) break;
            }
        }

        render_game_over(cur_sel, false, game_was_mp, place, saved);
        wait_and_push_frame();
    }

    if (quit) {
        cur_screen = title_screen;
        play_audio(SELECT_OPTION_SFX, true);
    }

    if (!game_was_mp && !quit) {
        cur_screen = game_screen;
        play_audio(SELECT_OPTION_SFX, true);
    }

    if (game_was_mp && !quit) {
        mp_drain_rx();

        //detect other console
        if (mp_handshake_blocking(MP_HANDSHAKE_TIMEOUT_US)) {
            play_audio(SELECT_OPTION_SFX, true);
        } else {
            play_audio(PIECE_LOCK_SFX, true);
            goto game_over_loop_start;
        }

        mp_sync_ready = false;
        mp_sync_awaiting = true;
        mp_send_u8(MP_PING, mp_ping_sync);
        sleep_ms(1);

        //sync with other console
        while (!mp_sync_ready) {
            mp_send_u8(MP_PING, mp_ping_sync);

            get_inputs();

            if (cur_inputs.b) {
                mp_sync_awaiting = false;
                play_audio(PIECE_LOCK_SFX, true);
                goto game_over_loop_start;
            }
            
            render_game_over(cur_sel, true, game_was_mp, -1, false);
            wait_and_push_frame();
        }

        mp_sync_awaiting = false;
        mp_sync_ready = false;
        multiplayer = true;

        cur_screen = game_screen;
    }

    play_audio(SILENCE_SONG, false);
}

int main() {
    //before any peripheral init: PIO, PWM and UART dividers are computed from clk_sys
    //set_sys_clock_khz(200000, true);

    //no stdio_init_all(): its UART would share uart0 with multiplayer
    board_detect();
    scores_init();  //may erase flash, so before core 1 and any interrupts start

    pio_init();
    multicore_launch_core1(pio_loop);
    apply_display_settings();  //the driver starts at 100% brightness

    init_inputs();
    mp_uart_init();  //before the audio: its interrupt sends the music sync
    init_audio();
    add_repeating_timer_ms(-SLEEP_READY_MS, send_sleep_ready, NULL, &sleep_ready_timer);
    add_repeating_timer_ms(-LOBBY_SEND_MS, send_lobby, NULL, &lobby_timer);

    init_game_blank();
    forget_player();

    cur_screen = title_screen;

    while (1) {
        switch (cur_screen) {
            case title_screen:
                main_menu_loop();
                break;
            case game_screen:
                game_loop();
                break;
            case game_over_screen:
                game_over_loop();
                break;
            case options_screen:
                options_loop();
                break;
            case mode_select_screen:
                mode_select_loop();
                break;
            case leaderboards_screen:
                leaderboards_loop();
                break;
            case lobby_screen:
                lobby_loop();
                break;
        }

        fade(320, 0);
        //scores from the other console are written while the screen is dark, unless a multiplayer game
        //is starting (both consoles are exchanging messages then)
        if (!multiplayer) scores_flush();
    }

    return 0;
}