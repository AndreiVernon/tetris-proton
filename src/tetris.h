#ifndef __TETRIS_H__
#define __TETRIS_H__

//playfield dims
#define M_WIDTH 10
#define M_HEIGHT 28  //20 visible rows + buffer zone

#define I_PIECE 0
#define O_PIECE 1
#define S_PIECE 2
#define Z_PIECE 3
#define T_PIECE 4
#define L_PIECE 5
#define J_PIECE 6
#define GARBAGE 7
#define EMPTY 67
#define GHOST 61
#define WALL 62
#define UNSELECTED_TEXT 62
#define OOB 63
#define SELECTED_TEXT 64
#define INACTIVE -1

typedef struct {
    int shape;          //shape id, 0-6
    int x, y;           //coords, x=0 is left and y=0 is bottom
    int rotation;       //0, 1=R, 2, 3=L
    uint8_t mask[25];   //shape mask
    int size;           //mask size
} Piece;

typedef enum {
    GENERATION = 0,
    FALLING,
    LOCK,
    CLEAR
} GamePhase;

extern uint8_t matrix[M_HEIGHT][M_WIDTH];
#define SCORE_MAX 9999999
extern uint32_t score;
extern uint32_t level;
extern volatile int game_over;
extern bool game_paused;
extern Piece active_piece;
extern Piece ghost_piece;
extern int held_piece_shape;
extern bool hold_avail;
extern int rand_bag[14];
extern int rand_bag_loc;
extern GamePhase cur_phase;

extern const uint8_t piece_masks[7][25];

extern bool multiplayer;
extern volatile int garbage_queue;

extern uint32_t game_start_time;
extern uint32_t game_paused_time;

//option defaults
#define MP_LEVEL_TIMER_DEF 20  //how long it takes to increase level by 1 in multiplayer
#define START_LEVEL_DEF 3
#define FIXED_LEVEL_SYSTEM_DEF true

extern int mp_level_timer, mp_level_timer_effective;
extern int start_level, start_level_effective;
extern bool fixed_level_system;

extern int final_time;
extern int total_lines_cleared;
extern int total_lines_sent, total_lines_rcvd;

extern volatile bool in_game;

void game_loop();
void init_game_blank();

#endif