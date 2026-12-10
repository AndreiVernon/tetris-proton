#ifndef __GRAPHICS_H__
#define __GRAPHICS_H__

#include "pico/stdlib.h"

#define SHOW_FPS 0  //top right counter: 1 = game frames per second, 2 = panel refreshes per second, 3 = both (frames orange, refreshes below)
#define FPS_WINDOW_MS 300  //how often the fps counter updates (averaged over this window)

void wait_and_push_frame();

void render_frame();
void render_main_menu(int cur_sel, bool mp_wait);
void render_options_menu(int cur_sel);
void render_game_options(int cur_sel);
void render_audio_options(int cur_sel);
void render_display_options(int cur_sel, int brightness_pct, uint32_t refresh_hz, int bits, int speed);
void render_game_over(int cur_sel, bool mp_wait, bool game_was_mp, int place, bool saved);
void render_record_confirm(int cur_sel, bool quitting);
void render_name_entry(const char *name, int cursor, int popup_sel, bool rude, uint32_t new_score);

#define HIGH_SCORES_SHOWN 4
void render_high_scores(int top);
void render_pause(int cur_sel);
void render_disconnected();

void fade(int duration_ms, bool dir);

#endif