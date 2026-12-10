#include <stdio.h>
#include <string.h>
#include "modes.h"
#include "tetris.h"

const mode_info_t mode_info[NUM_MODES] = {
    [MODE_CLASSIC]  = {"classic", {"score as much", "as you can"}, {0}, {0}, BOARD_CLASSIC, false},
    [MODE_SPRINT]   = {"sprint", {"clear %d lines", "fast as you can"}, {"first to clear", "%d lines wins"}, {20, 40}, BOARD_SPRINT_20, true},
    [MODE_CHEESE]   = {"cheese race", {"dig out %d rows", "of garbage fast"}, {0}, {10, 20, 40}, BOARD_CHEESE_10, true},
    [MODE_BLITZ]    = {"blitz", {"most points", "in 2 minutes"}, {"most points in", "2 minutes wins"}, {0}, BOARD_BLITZ, true},
    [MODE_SURVIVAL] = {"survival", {"survive the", "rising garbage"}, {0}, {0}, BOARD_SURVIVAL, true},
    [MODE_ZEN]      = {"zen", {"no game over", "just relax"}, {0}, {0}, BOARD_NONE, false},
    [MODE_BATTLE]   = {"battle", {"send garbage to", "top them out"}, {"send garbage to", "top them out"}, {0}, BOARD_NONE, false},
};

const game_mode_t mp_modes[NUM_MP_MODES] = {MODE_BATTLE, MODE_BLITZ, MODE_SPRINT};

const board_info_t board_info[NUM_BOARDS] = {
    [BOARD_CLASSIC]    = {"classic", false, false},
    [BOARD_SPRINT_20]  = {"sprint 20", true, true},
    [BOARD_SPRINT_40]  = {"sprint 40", true, true},
    [BOARD_CHEESE_10]  = {"cheese 10", true, true},
    [BOARD_CHEESE_20]  = {"cheese 20", true, true},
    [BOARD_CHEESE_40]  = {"cheese 40", true, true},
    [BOARD_BLITZ]      = {"blitz", false, false},
    [BOARD_SURVIVAL]   = {"survival", true, false},
};

static const mode_settings_t mode_settings_def[NUM_MODES] = {
    [MODE_CLASSIC]  = {1, 0, 0},
    [MODE_SPRINT]   = {1, 1, 0},
    [MODE_CHEESE]   = {1, 1, 0},
    [MODE_BLITZ]    = {1, 0, 0},
    [MODE_SURVIVAL] = {1, 0, 0},
    [MODE_ZEN]      = {1, 0, 0},
    [MODE_BATTLE]   = {1, 0, LEVEL_TIMER_DEF},
};

static const mode_settings_t mp_mode_settings_def[NUM_MODES] = {
    [MODE_SPRINT]   = {1, 1, 0},
    [MODE_BLITZ]    = {1, 0, 0},
    [MODE_BATTLE]   = {1, 0, LEVEL_TIMER_DEF},
};

mode_settings_t mode_settings[NUM_MODES];
mode_settings_t mp_mode_settings[NUM_MODES];

void mode_settings_reset() {
    memcpy(mode_settings, mode_settings_def, sizeof(mode_settings));
    memcpy(mp_mode_settings, mp_mode_settings_def, sizeof(mp_mode_settings));
}

game_mode_t cur_mode = MODE_CLASSIC;
int cur_lines;
int cur_level = 1;
int cur_gravity = 1;
int cur_level_timer = LEVEL_TIMER_DEF;

int mode_num_lengths(game_mode_t mode) {
    int n = 0;
    while (n < MAX_LENGTHS && mode_info[mode].lengths[n]) n++;
    return n;
}

int mode_line_goal(game_mode_t mode, const mode_settings_t *s) {
    if (!mode_num_lengths(mode)) return 0;
    return mode_info[mode].lengths[s->length];
}

void mode_setup(game_mode_t mode, const mode_settings_t *s) {
    cur_mode = mode;
    cur_lines = mode_line_goal(mode, s);
    cur_gravity = s->level;
    //blitz's option is only the gravity: its points always start at level 1
    cur_level = mode == MODE_BLITZ ? 1 : cur_gravity;
    cur_level_timer = s->timer;
}

board_t mode_board(game_mode_t mode) {
    if (mode >= NUM_SP_MODES || mode_info[mode].board == BOARD_NONE) return BOARD_NONE;
    return mode_info[mode].board + (mode_num_lengths(mode) ? mode_settings[mode].length : 0);
}

bool mode_levels_up(game_mode_t mode) {
    return mode == MODE_CLASSIC || mode == MODE_BLITZ;
}

void mode_description(game_mode_t mode, const mode_settings_t *s, bool mp, char lines[2][24]) {
    const char *const *desc = mp ? mode_info[mode].mp_desc : mode_info[mode].desc;
    for (int i = 0; i < 2; i++) snprintf(lines[i], sizeof(lines[i]), desc[i], mode_line_goal(mode, s));
}

void format_time_ms(uint32_t ms, char *text, int size) {
    snprintf(text, size, "%lu:%02lu.%02lu", ms / 60000, ms / 1000 % 60, ms / 10 % 100);
}

void format_board_value(board_t board, uint32_t value, char *text, int size) {
    if (board_info[board].timed) format_time_ms(value, text, size);
    else snprintf(text, size, "%06lu", value);
}
