#include <stdio.h>
#include <string.h>
#include "pico/multicore.h"
#include "hardware/watchdog.h"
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

//on the title screen with no input this long, on both consoles (or one alone), then at the end of the
//title song's current play, the fade out finishing as it ends; an idle mode would go before it
#define AUTO_SLEEP_MS (60 * 1000)
#define SLEEP_FADE_MS 250
#define SLEEP_READY_MS 250
#define PEER_GONE_MS 1000

static volatile int power_request = -1;  //from the other console, -1 for none
static volatile bool wake_request;

//sent to the other console every SLEEP_READY_MS
static volatile bool sleep_ready;
static volatile bool peer_sleep_ready;
static volatile bool peer_heard;
static volatile uint32_t peer_heard_ms;
static repeating_timer_t sleep_ready_timer;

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
    const bool present = peer_heard && to_ms_since_boot(get_absolute_time()) - peer_heard_ms < PEER_GONE_MS;
    return !present || peer_sleep_ready;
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

//0 - sleep, 1 - restart, 2 - cancel; true if it slept
static bool power_menu_loop() {
    int cur_sel = 0;

    while (1) {
        get_inputs();
        if (power_request >= 0) return false;  //the other console chose first: the title loop follows it
        move_selection(&cur_sel, 3);

        if (cur_inputs.b || (cur_sel == 2 && cur_inputs.a)) {
            play_audio(SELECT_OPTION_SFX, true);
            return false;
        }

        if (cur_inputs.a) {
            play_audio(SELECT_OPTION_SFX, true);
            mp_send_u8(MP_POWER, cur_sel == 0 ? mp_power_sleep : mp_power_restart);
            if (cur_sel == 1) restart();
            sleep_loop(SLEEP_FADE_MS);
            return true;
        }

        render_power_menu(cur_sel);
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

    render_main_menu(cur_sel, false);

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
                mp_send_u8(MP_POWER, mp_power_sleep);  //it may not have seen this one get ready yet
                sleep_loop(song_left < 0 ? SLEEP_FADE_MS : song_left);
                slept = away = true;
            }
        }

        if (power_request == mp_power_restart) restart();
        if (power_request == mp_power_sleep) {
            sleep_loop(SLEEP_FADE_MS);
            slept = away = true;
        }

        if (slept) {
            render_main_menu(cur_sel, false);
            fade(250, 1);
            play_audio(TITLE_SONG, false);
        }
        if (away) {
            last_input_ms = to_ms_since_boot(get_absolute_time());
            continue;  //the input that ended it (a, b or the wake press) would count here too
        }

        if (cur_inputs.up) {
            cur_sel = (cur_sel - 1 + NUM_OPTS) % NUM_OPTS;
            play_audio(SWITCH_OPTION_SFX, true);
        }

        if (cur_inputs.down) {
            cur_sel = (cur_sel + 1 + NUM_OPTS) % NUM_OPTS;
            play_audio(SWITCH_OPTION_SFX, true);
        }

        if (cur_inputs.a) {
            break;
        }

        render_main_menu(cur_sel, false);
        wait_and_push_frame();
    }
    sleep_ready = false;

    if (cur_sel == 0) {
        multiplayer = false;
        cur_screen = game_screen;
        play_audio(SELECT_OPTION_SFX, true);
    }

    if (cur_sel == 1) {
        mp_drain_rx();

        //detect other console
        if (mp_handshake_blocking(MP_HANDSHAKE_TIMEOUT_US)) {
            play_audio(SELECT_OPTION_SFX, true);
        } else {
            play_audio(PIECE_LOCK_SFX, true);
            goto main_menu_loop_start;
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
                goto main_menu_loop_start;
            }
            
            render_main_menu(cur_sel, true);
            wait_and_push_frame();
            power_request = -1;  //waiting for a game, not on the title screen
        }

        mp_sync_awaiting = false;
        mp_sync_ready = false;
        multiplayer = true;

        cur_screen = game_screen;
    }

    if (cur_sel == 2) {
        play_audio(SELECT_OPTION_SFX, true);
        cur_screen = high_scores_screen;
    }

    if (cur_sel == 3) {
        play_audio(SELECT_OPTION_SFX, true);
        cur_screen = options_screen;
    }

    if (cur_screen != options_screen && cur_screen != high_scores_screen) play_audio(SILENCE_SONG, false);
}

static void admin_loop();

//the table can change while it's shown (scores from the other console): no blank space below the last
static int clamp_scores_top(int top) {
    if (top > num_high_scores) top = num_high_scores;
    while (top > 0 && high_scores_fit(top - 1) == num_high_scores - top + 1) top--;
    return top;
}

void high_scores_loop() {
    int top = 0;

    render_high_scores(top, -1);
    fade(250, 1);

    play_audio(TITLE_SONG, false);

    while (1) {
        get_inputs();
        top = clamp_scores_top(top);

        if (raw_inputs.select && raw_inputs.start && raw_inputs.a && (cur_inputs.a || cur_inputs.start || cur_inputs.select)) {
            admin_loop();
            top = 0;
            continue;  //its last input (b) would count here too
        }

        if (cur_inputs.up_scroll && top > 0) {
            top--;
            play_audio(SWITCH_OPTION_SFX, true);
        }

        if (cur_inputs.down_scroll && top + high_scores_fit(top) < num_high_scores) {
            top++;
            play_audio(SWITCH_OPTION_SFX, true);
        }

        if (cur_inputs.b) {
            play_audio(SELECT_OPTION_SFX, true);
            break;
        }

        render_high_scores(top, -1);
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
    start_level = START_LEVEL_DEF;
    fixed_level_system = FIXED_LEVEL_SYSTEM_DEF;
    mp_level_timer = MP_LEVEL_TIMER_DEF;
}

//refresh depends on brightness and bit depth: a fixed rate above the new limit becomes the limit
static void apply_display_settings() {
    max_refresh_hz = display_max_refresh(brightness_value(), bit_depth);
    if (refresh_setting >= max_refresh_hz) refresh_setting = 0;
    display_configure(brightness_value(), refresh_setting, bit_depth);
}

//from the other console, applied by the main loop; -1 = none
static volatile int32_t peer_display = -1;

uint32_t display_settings_packed() {
    uint32_t refresh = 0;
    for (int i = 0; i < REFRESH_RATES; i++) {
        if (refresh_rates[i] == refresh_setting) refresh = i + 1;
    }
    return (brightness_level << 8) | (refresh << 4) | (bit_depth - BIT_DEPTH_MIN);
}

void display_settings_peer(uint32_t packed) {
    peer_display = packed;
}

void display_settings_tick() {
    const int32_t packed = peer_display;
    if (packed < 0) return;
    peer_display = -1;

    const int level = (packed >> 8) & 0xF;
    const int refresh = (packed >> 4) & 0xF;
    const int bits = (packed & 0xF) + BIT_DEPTH_MIN;
    if (level >= BRIGHTNESS_LEVELS || refresh > REFRESH_RATES || bits > DISPLAY_MAX_BITS) return;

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
    move_selection(cur_sel, 5);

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
//game page: 0 - hard drop dir, 1 - starting level, 2 - goal (variable vs fixed),
//3 - mp gravity time, 4 - back, 5 - reset
//returns true to go back to the options menu
static bool game_options_input(int *cur_sel) {
    move_selection(cur_sel, 6);
    const int sel = *cur_sel;

    //numerical adjustment
    if (cur_inputs.left || cur_inputs.right) {
        if (sel == 1) {
            if (cur_inputs.left && start_level > 1) {
                start_level--;
                play_audio(MOVE_SFX, true);
            } else if (cur_inputs.right && start_level < 15) {
                start_level++;
                play_audio(MOVE_SFX, true);
            } else {
                play_audio(PIECE_LOCK_SFX, true);
            }
        }

        if (sel == 3) {
            if (cur_inputs.left && mp_level_timer > 1) {
                mp_level_timer--;
                play_audio(MOVE_SFX, true);
            } else if (cur_inputs.right && mp_level_timer < 41) {
                mp_level_timer++;
                play_audio(MOVE_SFX, true);
            } else {
                play_audio(PIECE_LOCK_SFX, true);
            }
        }
    }

    //specific options adjustment
    if (cur_inputs.left_edge || cur_inputs.right_edge) {
        if (sel == 0) {
            hard_drop_dir = !hard_drop_dir;
            play_audio(SWITCH_OPTION_SFX, true);
        }

        if (sel == 2) {
            fixed_level_system = !fixed_level_system;
            play_audio(SWITCH_OPTION_SFX, true);
        }
    }

    if (sel == 5 && cur_inputs.a) {
        reset_game_options();
        play_audio(SELECT_OPTION_SFX, true);
    }

    //go back
    if ((sel == 4 && cur_inputs.a) || cur_inputs.b) {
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
    move_selection(cur_sel, 5);
    const int sel = *cur_sel;

    if (cur_inputs.left_edge || cur_inputs.right_edge) {
        if (sel == 0) {
            if (cur_inputs.left_edge) song_choice = (song_choice - 1 + 4) % 4;
            if (cur_inputs.right_edge) song_choice = (song_choice + 1 + 4) % 4;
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
            move_selection(&cur_sel, OPTIONS_MENU_ITEMS);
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

        render_code_entry("password", code, PASSWORD_LEN, cursor);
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

static void remove_score_loop() {
    int sel = 0, top = 0;

    while (1) {
        get_inputs();
        if (scores_admin_contested()) return;
        if (sel >= num_high_scores) sel = num_high_scores ? num_high_scores - 1 : 0;

        if (cur_inputs.up_scroll && sel > 0) {
            sel--;
            play_audio(SWITCH_OPTION_SFX, true);
        }

        if (cur_inputs.down_scroll && sel < num_high_scores - 1) {
            sel++;
            play_audio(SWITCH_OPTION_SFX, true);
        }

        if (cur_inputs.b) {
            play_audio(SELECT_OPTION_SFX, true);
            return;
        }

        if (cur_inputs.a && num_high_scores) {
            play_audio(SELECT_OPTION_SFX, true);
            char name[NAME_LEN + 1], question[NAME_LEN + 2];
            name_text(high_scores[sel].name, name);
            snprintf(question, sizeof(question), "%s?", name);
            if (admin_confirm("remove", question, false)) scores_remove(sel);
            continue;
        }

        top = clamp_scores_top(top);
        if (sel < top) top = sel;
        while (sel >= top + high_scores_fit(top)) top++;

        render_high_scores(top, num_high_scores ? sel : -1);
        wait_and_push_frame();
    }
}

static bool name_entry_loop(uint32_t new_score, int *saved_place);

#define SCORE_DIGITS 7

//the score's digits, then its name
static void add_score_loop() {
    char digits[SCORE_DIGITS];
    memset(digits, '0', SCORE_DIGITS);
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
            if (cursor < SCORE_DIGITS - 1) {
                cursor++;
                play_audio(MOVE_SFX, true);
            } else {
                uint32_t value = 0;
                for (int i = 0; i < SCORE_DIGITS; i++) value = value * 10 + (digits[i] - '0');
                play_audio(SELECT_OPTION_SFX, true);
                int place;
                if (name_entry_loop(value, &place)) return;
            }
        } else if (cur_inputs.b) {
            play_audio(MOVE_SFX, true);
            if (cursor == 0) return;
            cursor--;
        }

        render_code_entry("add score", digits, SCORE_DIGITS, cursor);
        wait_and_push_frame();
    }
}

static void admin_menu_loop() {
    if (!password_loop()) return;

    int cur_sel = 0;  //0 - reset scores, 1 - remove score, 2 - add score, 3 - back

    while (1) {
        get_inputs();
        if (scores_admin_contested()) return;
        move_selection(&cur_sel, 4);

        if (cur_inputs.b || (cur_sel == 3 && cur_inputs.a)) {
            play_audio(SELECT_OPTION_SFX, true);
            return;
        }

        if (cur_inputs.a) {
            play_audio(SELECT_OPTION_SFX, true);
            if (cur_sel == 0) {
                if (admin_confirm("reset", "all scores?", true)) scores_reset();
            } else if (cur_sel == 1) {
                remove_score_loop();
            } else {
                add_score_loop();
            }
        }

        render_admin_menu(cur_sel);
        wait_and_push_frame();
    }
}

//select + start + a on the high scores screen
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

//true once the score is saved, false if backed out of the first letter
static bool name_entry_loop(uint32_t new_score, int *saved_place) {
    char name[NAME_LEN];
    memset(name, ' ', NAME_LEN);
    int cursor = 0;
    int popup_sel = -1;  //-1 while editing, 0 - save, 1 - cancel
    bool rude = false;

    while (1) {
        get_inputs();

        if (popup_sel >= 0) {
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
                    *saved_place = scores_save(name, new_score);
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

        render_name_entry(name, cursor, popup_sel, rude, new_score);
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

void game_over_loop() {
    int cur_sel = 0;
    bool quit = false;

    bool game_was_mp = multiplayer;
    multiplayer = false;

    uint32_t gameover_start_time = to_ms_since_boot(get_absolute_time());

    //sp: 0 - play again, 1 - save score (only with a place), last - quit
    //mp: 0 - rematch, 1 - quit
    bool saved = false;
    int saved_place = -1;
    int place = game_was_mp ? -1 : scores_place(score);

    render_game_over(cur_sel, false, game_was_mp, place, saved);
    fade(250, 1);

    play_audio(ENDING_SONG, false);

    while (1) {
        game_over_loop_start:
        get_inputs();

        //scores from the other console can move this one's place
        place = saved ? saved_place : game_was_mp ? -1 : scores_place(score);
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
                saved = name_entry_loop(score, &saved_place);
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

    init_game_blank();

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
            case high_scores_screen:
                high_scores_loop();
                break;
        }

        fade(320, 0);
        //scores from the other console are written while the screen is dark, unless a multiplayer game
        //is starting (both consoles are exchanging messages then)
        if (!multiplayer) scores_flush();
    }

    return 0;
}