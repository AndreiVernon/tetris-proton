#ifndef __MAIN_H__
#define __MAIN_H__

#include <stdint.h>

typedef enum {
    title_screen,
    options_screen,
    game_screen,
    game_over_screen,
    high_scores_screen,
} screen_t;

extern screen_t cur_screen;

//from the UART interrupt: the other console's power menu choice (mp_ctrl_power_*)
void power_peer(uint8_t ctrl);

//display options, synced with the other console's alongside the audio settings:
//brightness level, refresh rate index (0 = fastest) and bit depth, one nibble each
uint32_t display_settings_packed();
//from the UART interrupt; the main loop applies it in display_settings_tick
void display_settings_peer(uint32_t packed);
void display_settings_tick();

#endif