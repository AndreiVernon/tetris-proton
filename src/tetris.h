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
//1 = topped out or lost, -1 = won (multiplayer) or finished (sprint, cheese race, blitz), 2 = quit,
//3 = restart, 4 = tie (multiplayer blitz)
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

#define MAX_LEVEL 15

extern uint32_t final_time_ms;
extern int total_lines_cleared;
extern int cheese_cleared;  //garbage rows cleared
extern int total_lines_sent, total_lines_rcvd;

//time played, pauses left out
uint32_t game_time_ms();

extern volatile bool in_game;

void game_loop();
void init_game_blank();

//the idle demo, until stop() (called each frame after the buttons are read) says so
void demo_play(bool (*stop)(void));
extern bool demo_mode;
extern int pieces_spawned, pieces_locked;  //this game

#endif