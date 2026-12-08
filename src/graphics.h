#ifndef __GRAPHICS_H__
#define __GRAPHICS_H__

#include "pico/stdlib.h"

#define SHOW_FPS 1  //top right counter: 1 = game frames per second, 2 = panel refreshes per second
#define FPS_WINDOW_MS 100  //how often the fps counter updates (averaged over this window)
#define SHOW_GRADIENT_TEST 1  //title screen: 0-63 grey ramp on the second-to-last row, one level per column

void wait_and_push_frame();

void render_frame();
void render_main_menu(int cur_sel, bool mp_wait);
void render_options(int cur_sel);
void render_game_over(int cur_sel, bool mp_wait, bool game_was_mp);
void render_pause(int cur_sel);
void render_disconnected();

void fade(int duration_ms, bool dir);

#endif