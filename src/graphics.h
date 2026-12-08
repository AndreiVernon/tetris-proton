#ifndef __GRAPHICS_H__
#define __GRAPHICS_H__

#include "pico/stdlib.h"

#define SHOW_FPS 1  //1 = draw frames pushed per second in the top right corner
#define FPS_WINDOW_MS 100  //how often the fps counter updates (averaged over this window)

void wait_and_push_frame();

void render_frame();
void render_main_menu(int cur_sel, bool mp_wait);
void render_options(int cur_sel);
void render_game_over(int cur_sel, bool mp_wait, bool game_was_mp);
void render_pause(int cur_sel);
void render_disconnected();

void fade(int duration_ms, bool dir);

#endif