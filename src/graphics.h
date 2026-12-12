#ifndef __GRAPHICS_H__
#define __GRAPHICS_H__

#include "pico/stdlib.h"
#include "modes.h"

//top right counter: 0 = off, 1 = game frames per second, 2 = panel refreshes per second,
//3 = both (frames orange, refreshes below)
#define SHOW_FPS_DEF 0
#define SHOW_FPS_MODES 4
extern int show_fps;
#define FPS_WINDOW_MS 300  //how often the fps counter updates (averaged over this window)

#define CLEAR_EFFECT_DEF true
extern bool clear_effect;  //cleared lines burst into pixels

void wait_and_push_frame();

//a cleared matrix row bursts away from (origin_x, origin_y), in 1/256 px from the matrix's bottom left
void burst_row(const uint8_t *cells, int row, int32_t origin_x, int32_t origin_y);
void clear_bursts();

void render_frame();
//the game screen with a big 3, 2 or 1 over the playfield; 0 for none
void render_countdown(int n);
void render_main_menu(int cur_sel);
void render_options_menu(int cur_sel);
void render_game_options(int cur_sel);
void render_audio_options(int cur_sel);
void render_display_options(int cur_sel, int brightness_pct, uint32_t refresh_hz, int bits, int speed);
void render_game_over(int cur_sel, bool mp_wait, bool game_was_mp, int place, bool saved);
void render_record_confirm(int cur_sel, bool quitting);
//value: the score or time being saved, as shown
void render_name_entry(const char *name, int cursor, int popup_sel, bool rude, const char *value);
//the last name saved, offered for this score: yes or new name
void render_name_reuse(const char *name, int cur_sel);

//the highlighted mode's description in place of a title, then the modes and back (last): back at
//the bottom and the modes centered above it, or all scrolled if they don't fit
void render_mode_select(char desc[2][24], const char *const names[], int count, int cur_sel);
//the description, the options, then start and back
void render_mode_options(char desc[2][24], const char *const labels[], const char *const values[], int num_opts, int cur_sel);
//titled list, scrolled to keep the selection in view
void render_list(const char *title, const char *const items[], int count, int cur_sel);
//multiplayer lobby: what it waits for, and back
void render_lobby_wait(const char *line1, const char *line2);

//how many scores fit on the screen starting from top
int high_scores_fit(board_t board, int top);
//selected: highlighted score, -1 for none. prev, next: arrows toward the board's other line counts
void render_high_scores(board_t board, int top, int selected, bool prev, bool next);
//titled row of letter slots: password, score digits. seps: a character after each slot
//(space for none), or NULL
void render_code_entry(const char *title, const char *code, int len, int cursor, const char *seps);
void render_admin_menu(int cur_sel);
//idle_demo: idle shows the demo instead of sleeping; demo_length: how long it runs, as shown
void render_power_menu(int cur_sel, bool idle_demo, const char *demo_length);
//the idle demo: the clear just made, shown under the playfield for a moment
void show_clear_caption(int lines, int tspin, bool b2b, int combo, bool perfect);
//the idle demo's other screen: the logo and what to do
void render_demo_title();
void render_admin_confirm(const char *line1, const char *line2, bool line1_red, int cur_sel);
void render_pause(int cur_sel, bool can_restart);
void render_disconnected();

void fade(int duration_ms, bool dir);

#endif
