#ifndef __MODES_H__
#define __MODES_H__

#include <stdint.h>
#include <stdbool.h>

typedef enum {
    MODE_CLASSIC,
    MODE_SPRINT,
    MODE_CHEESE,
    MODE_BLITZ,
    MODE_SURVIVAL,
    MODE_ZEN,
    NUM_SP_MODES,
    MODE_BATTLE = NUM_SP_MODES,  //multiplayer only
    NUM_MODES,
} game_mode_t;

//multiplayer: battle, then blitz and sprint as races
#define NUM_MP_MODES 3
extern const game_mode_t mp_modes[NUM_MP_MODES];

//a leaderboard: one per mode, one per line count for sprint and cheese race
typedef enum {
    BOARD_NONE = -1,
    BOARD_CLASSIC,
    BOARD_SPRINT_20,
    BOARD_SPRINT_40,
    BOARD_CHEESE_10,
    BOARD_CHEESE_20,
    BOARD_CHEESE_40,
    BOARD_BLITZ,
    BOARD_SURVIVAL,
    NUM_BOARDS,
} board_t;

#define MAX_LENGTHS 4
#define BLITZ_MS (2 * 60 * 1000)
//battle: seconds per level, or this for none
#define LEVEL_TIMER_DEF 20
#define LEVEL_TIMER_OFF 41

typedef struct {
    const char *name;
    const char *desc[2];             //%d: the line count
    const char *mp_desc[2];          //as a multiplayer race, if it is one
    uint8_t lengths[MAX_LENGTHS];    //line counts to choose from, 0-ended
    board_t board;                   //for the first line count; the others follow it
    bool timed;                      //3-2-1 before the start, board hidden while paused
} mode_info_t;

typedef struct {
    const char *name;
    bool timed;          //a time in ms rather than a score
    bool lower_better;
} board_info_t;

extern const mode_info_t mode_info[NUM_MODES];
extern const board_info_t board_info[NUM_BOARDS];

//chosen on each mode's page
typedef struct {
    int level;
    int length;  //index into lengths
    int timer;   //battle's level timer
} mode_settings_t;

extern mode_settings_t mode_settings[NUM_MODES];     //singleplayer
extern mode_settings_t mp_mode_settings[NUM_MODES];  //the host's, in multiplayer
//both back to the defaults: at boot, and for the next player after sleep
void mode_settings_reset();

//the game being played
extern game_mode_t cur_mode;
extern int cur_lines;        //line goal, 0 for none
extern int cur_level;        //starting level
extern int cur_gravity;      //pieces fall at least this level's speed
extern int cur_level_timer;  //battle

void mode_setup(game_mode_t mode, const mode_settings_t *s);

int mode_num_lengths(game_mode_t mode);
int mode_line_goal(game_mode_t mode, const mode_settings_t *s);
//the singleplayer leaderboard for the mode's current settings
board_t mode_board(game_mode_t mode);
//the level goes up with lines cleared; in the other modes it's only the gravity, shown as such
bool mode_levels_up(game_mode_t mode);
void mode_description(game_mode_t mode, const mode_settings_t *s, bool mp, char lines[2][24]);

void format_time_ms(uint32_t ms, char *text, int size);
//a score or time as shown in tables
void format_board_value(board_t board, uint32_t value, char *text, int size);

#endif
