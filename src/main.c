#include "pico/multicore.h"
#include "main.h"
#include "display.h"
#include "input.h"
#include "tetris.h"
#include "graphics.h"
#include "sound.h"
#include "multiplayer.h"
#include "board.h"

screen_t cur_screen;

bool initial_boot = true;

void main_menu_loop() {
    multiplayer = false;
    mp_sync_awaiting = false;
    mp_sync_ready = false;
    mp_drain_rx();

    int cur_sel = 0;
    int NUM_OPTS = 3;

    render_main_menu(cur_sel, false);

    if (initial_boot) fade(2500, 1);
    else fade(600, 1);
    initial_boot = false;

    play_audio(TITLE_SONG, false);

    while (1) {
        main_menu_loop_start:
        get_inputs();

        if (cur_inputs.up) {
            cur_sel = (cur_sel - 1 + NUM_OPTS) % NUM_OPTS;
            play_audio(SWITCH_OPTION_SFX, true);
        }

        if (cur_inputs.down) {
            cur_sel = (cur_sel + 1 + NUM_OPTS) % NUM_OPTS;
            play_audio(SWITCH_OPTION_SFX, true);
        }

        if (cur_inputs.a || cur_inputs.start) {
            break;
        }

        render_main_menu(cur_sel, false);
        wait_and_push_frame();
    }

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
        mp_send_msg_packed(mp_msg_ping, 2);
        sleep_ms(1);

        //sync with other console
        while (!mp_sync_ready) {
            mp_send_msg_packed(mp_msg_ping, 2);

            get_inputs();

            if (cur_inputs.b) {
                mp_sync_awaiting = false;
                play_audio(PIECE_LOCK_SFX, true);
                goto main_menu_loop_start;
            }
            
            render_main_menu(cur_sel, true);
            wait_and_push_frame();
        }

        mp_sync_awaiting = false;
        mp_sync_ready = false;
        multiplayer = true;

        cur_screen = game_screen;
    }

    if (cur_sel == 2) {
        play_audio(SELECT_OPTION_SFX, true);
        cur_screen = options_screen;
    }

    if (cur_screen != options_screen) play_audio(SILENCE_SONG, false);
}


//brightness in percent of the default
static const uint16_t brightness_levels[] = {25, 35, 45, 55, 65, 75, 85, 100, 141, 200, 250};
#define BRIGHTNESS_LEVELS ((int)(sizeof(brightness_levels) / sizeof(brightness_levels[0])))
#define BRIGHTNESS_LEVEL_DEF 2  //45%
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

static void reset_display_options() {
    brightness_level = BRIGHTNESS_LEVEL_DEF;
    refresh_setting = 0;
    bit_depth = BIT_DEPTH_DEF;
    // test_speed = TEST_SPEED_DEF;
    // display_reset_min_pulse();
    apply_display_settings();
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

    if (*cur_sel == 4 && (cur_inputs.a || cur_inputs.start)) {
        reset_display_options();
        play_audio(SELECT_OPTION_SFX, true);
    }

    if ((*cur_sel == 3 && (cur_inputs.a || cur_inputs.start)) || cur_inputs.b) {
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

    if (sel == 5 && (cur_inputs.a || cur_inputs.start)) {
        reset_game_options();
        play_audio(SELECT_OPTION_SFX, true);
    }

    //go back
    if ((sel == 4 && (cur_inputs.a || cur_inputs.start)) || cur_inputs.b) {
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

    if (sel == 4 && (cur_inputs.a || cur_inputs.start)) {
        reset_audio_settings();
        play_audio(SELECT_OPTION_SFX, true);
    }

    if ((sel == 3 && (cur_inputs.a || cur_inputs.start)) || cur_inputs.b) {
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
            if (cur_inputs.b || (cur_sel == 3 && (cur_inputs.a || cur_inputs.start))) {
                play_audio(SELECT_OPTION_SFX, true);
                break;
            }
            if (cur_inputs.a || cur_inputs.start) {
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
void game_over_loop() {
    int cur_sel = 0;
    int NUM_OPTS = 2;

    bool game_was_mp = multiplayer;
    multiplayer = false;

    uint32_t gameover_start_time = to_ms_since_boot(get_absolute_time());;

    //sp
    //0 retry
    //1 quit

    //mp
    //0 rematch
    //1 quit
    
    render_game_over(cur_sel, false, game_was_mp);
    fade(250, 1);

    play_audio(ENDING_SONG, false);

    while (1) {
        game_over_loop_start:
        get_inputs();

        if (((to_ms_since_boot(get_absolute_time()) - gameover_start_time) / 1000) > 20) {
            cur_sel = 1;
            break;
        }

        if (cur_inputs.up) {
            cur_sel = (cur_sel - 1 + NUM_OPTS) % NUM_OPTS;
            play_audio(SWITCH_OPTION_SFX, true);
        }

        if (cur_inputs.down) {
            cur_sel = (cur_sel + 1 + NUM_OPTS) % NUM_OPTS;
            play_audio(SWITCH_OPTION_SFX, true);
        }

        if (cur_inputs.a || cur_inputs.start) {
            break;
        }

        render_game_over(cur_sel, false, game_was_mp);
        wait_and_push_frame();
    }

    if (cur_sel == 1) {
        cur_screen = title_screen;
        play_audio(SELECT_OPTION_SFX, true);
    }

    if (!game_was_mp && cur_sel == 0) {
        cur_screen = game_screen;
        play_audio(SELECT_OPTION_SFX, true);
    }

    if (game_was_mp && cur_sel == 0) {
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
        mp_send_msg_packed(mp_msg_ping, 2);
        sleep_ms(1);

        //sync with other console
        while (!mp_sync_ready) {
            mp_send_msg_packed(mp_msg_ping, 2);

            get_inputs();

            if (cur_inputs.b) {
                mp_sync_awaiting = false;
                play_audio(PIECE_LOCK_SFX, true);
                goto game_over_loop_start;
            }
            
            render_game_over(cur_sel, true, game_was_mp);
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

    pio_init();
    multicore_launch_core1(pio_loop);
    apply_display_settings();  //the driver starts at 100% brightness

    init_inputs();
    mp_uart_init();  //before the audio: its interrupt sends the music sync
    init_audio();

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
        }

        fade(320, 0);
    }

    return 0;
}