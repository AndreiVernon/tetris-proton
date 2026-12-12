#ifndef __MAIN_H__
#define __MAIN_H__

#include <stdint.h>
#include <stdbool.h>

typedef enum {
    title_screen,
    options_screen,
    mode_select_screen,
    game_screen,
    game_over_screen,
    leaderboards_screen,
    lobby_screen,
} screen_t;

extern screen_t cur_screen;

//from the UART interrupt: the other console's power menu choice (mp_power_t)
void power_peer(uint8_t ctrl);
void power_peer_sleep_ready(bool ready);
struct mp_lobby_s;
void lobby_peer(const struct mp_lobby_s *msg);

//display options, synced with the other console's alongside the audio settings: idle sleeps
//instead of the demo (bit 15), demo length index (3 bits), then brightness level, refresh rate
//index (0 = fastest) and bit depth, one nibble each
uint32_t display_settings_packed();
//from the UART interrupt; the main loop applies it in display_settings_tick
void display_settings_peer(uint32_t packed);
void display_settings_tick();

#endif