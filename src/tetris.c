#include <math.h>
#include <string.h>
#include "pico/stdlib.h"
#include "pico/rand.h"
#include "hardware/sync.h"
#include "main.h"
#include "tetris.h"
#include "graphics.h"
#include "input.h"
#include "sound.h"
#include "multiplayer.h"
#include "modes.h"
#include "demo.h"

#define DISCONNECT_CHECK_MS 80  //check for connection presence every x ms
#define PING_INTERVAL_MS 20  //several pings per check window, so one lost byte isn't a disconnect
#define PAUSE_RESUME_DELAY_MS 200  //after pausing, resuming is ignored for this long
#define GAME_START_JINGLE_MS 3150

#define GENERATION_DELAY 0.1  //in s
#define GRAVITY_INCREASE 0.007
#define GRAVITY_SOFT_MULT 20  //how much soft drop multiplies gravity by

#define FIXED_LINES_PER_LEVEL 8

#define LOCK_DOWN_TIMER 0.5  //in s
#define LOCK_RESET_LIMIT 15

#define COUNTDOWN_STEP_MS 1000
#define CHEESE_ON_BOARD 10  //cheese race rows in play at once
//survival: a garbage row this long after the start, then sooner after each one
#define SURVIVAL_FIRST_MS 9000
#define SURVIVAL_STEP_MS 150
#define SURVIVAL_MIN_MS 1000

uint8_t matrix[M_HEIGHT][M_WIDTH] = {0};

uint32_t score = 0;
uint32_t level = 1;
int total_lines_cleared = 0;
int total_lines_sent = 0;
int total_lines_rcvd = 0;
double gravity = 1;  //secs to fall one row
volatile int game_over = 0;  //1 = lose, -1 = win, 2 = quit

Piece active_piece = {0};  //currently active piece
Piece ghost_piece = {0};  //ghost piece / shadow of active piece

int held_piece_shape = INACTIVE;  //shape of held piece
bool hold_avail = true;  //can hold piece

int rand_bag[14] = {0};  //bag of upcoming pieces
int rand_bag_loc = 0;  //index of bag

GamePhase cur_phase = GENERATION;

bool game_paused = false;  //1 = pause, 2 = mp connection lost, 3 = mp connection just lost

uint32_t game_start_time;  //in ms
uint32_t game_paused_time;  //in ms
uint32_t final_time_ms;
static bool final_time_set;

static bool blitz_time_up;
#define BLITZ_RESULT_WAIT_MS 1000  //multiplayer blitz: for the other console's final score
#define SPRINT_TIE_WAIT_MS 100

int cheese_cleared = 0;
static int cheese_added;
static int rows_risen;  //survival
static uint32_t next_rise_ms;

volatile int generation_timer_flag = -1;  //-1 = not armed, 0 = armed, 1 = fired
repeating_timer_t generation_timer = {0};

bool gravity_armed = false;
bool soft_drop_active = false;
uint64_t last_drop_time_us = 0;

volatile int lock_timer_flag = -1;  //-1 = not armed, 0 = armed, 1 = fired
repeating_timer_t lock_timer = {0};
int lock_reset_count = 0;  //moves/rotations used since the piece first landed on its lowest row
bool has_landed = false;  //piece has touched a surface since reaching its lowest row
int lowest_height_reached = M_HEIGHT;  //lowest matrix row any block of the piece has reached

bool multiplayer = false;
volatile int garbage_queue = 0;  //neg is receiving, pos is sending

int cur_sel = 0;  //for pause menu


//back-to-back active flag
bool back_to_back_active = false;
//combo counter: -1 means no active combo streak
int combo_counter = -1;
bool active_piece_last_action_was_rotate = false;
int last_kick_index = 0;  //wall kick test (0-4) used by the last successful rotation

volatile bool in_game = false;
int game_connected = true;

bool demo_mode = false;
int pieces_spawned = 0;
int pieces_locked = 0;

//from bottom left to top right
const uint8_t piece_masks[7][25] = {
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},  // I (0)
    {1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},  // O (1)
    {0, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},  // S (2)
    {0, 0, 0, 0, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},  // Z (3)
    {0, 0, 0, 1, 1, 1, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},  // T (4)
    {0, 0, 0, 1, 1, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},  // L (5)
    {0, 0, 0, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}   // J (6)
};  //      ||       ||       || (3x3)

static const int8_t rotate_offset_data[4][5][2] = {
    {{0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}},   //0
    {{0, 0}, {1, 0}, {1, -1}, {0, 2}, {1, 2}},  //R
    {{0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}},   //2
    {{0, 0}, {-1, 0}, {-1, -1}, {0, 2}, {-1, 2}}//L
};

//ccw at even indices, cw at odd indices
static const int8_t rotate_offset_data_i_base[8][2] = {
    {0, -1},    //0->L
    {1, 0},     //0->R
    {-1, 0},    //R->0
    {0, -1},    //R->2
    {0, 1},     //2->R
    {-1, 0},    //2->L
    {1, 0},     //L->2
    {0, 1}      //L->0
};

static const int8_t rotate_offset_data_i_arika[8][5][2] = {
    {{0,0}, {2,0}, {-1,0}, {-1,2}, {2,-1}},   //0->L
    {{0,0}, {-2,0}, {1,0}, {1,2}, {-2,-1}},   //0->R
    {{0,0}, {2,0}, {-1,0}, {2,1}, {-1,-2}},   //R->0
    {{0,0}, {-1,0}, {2,0}, {-1,2}, {2,-1}},   //R->2
    {{0,0}, {-2,0}, {1,0}, {-2,1}, {1,-1}},   //2->R
    {{0,0}, {2,0}, {-1,0}, {2,1}, {-1,-1}},   //2->L
    {{0,0}, {1,0}, {-2,0}, {1,2}, {-2,-1}},   //L->2
    {{0,0}, {-2,0}, {1,0}, {-2,1}, {1,-2}}    //L->0
};

void gen_rand_bag(bool second_half);

void init_game_blank() {
    memset(matrix, EMPTY, sizeof(matrix));
    memset(rand_bag, INACTIVE, sizeof(rand_bag));
}

void update_gravity() {
    const uint32_t g = level < (uint32_t)cur_gravity ? (uint32_t)cur_gravity : level;
    //(0.8 - ((g - 1) * 0.007))^(g - 1)
    gravity = pow((0.8 - ((g - 1) * GRAVITY_INCREASE)), (g - 1));
}

//returns time in ms
uint32_t get_game_time() {
    return to_ms_since_boot(get_absolute_time()) - game_start_time;
}

//0 before the start, stopped at the end
uint32_t game_time_ms() {
    if (final_time_set) return final_time_ms;
    if (!in_game) return 0;
    return game_paused ? game_paused_time - game_start_time : get_game_time();
}

static bool battle() {
    return multiplayer && cur_mode == MODE_BATTLE;
}

void reset_game() {
    //clear the playfield
    memset(matrix, EMPTY, sizeof(matrix));
    clear_bursts();

    score = 0;
    level = cur_level;
    total_lines_cleared = 0;
    update_gravity();

    cheese_cleared = 0;
    cheese_added = 0;
    rows_risen = 0;
    next_rise_ms = SURVIVAL_FIRST_MS;
    final_time_ms = 0;
    final_time_set = false;
    blitz_time_up = false;
    mp_peer_final_heard = false;

    game_over = 0;
    game_paused = false;
    game_start_time = to_ms_since_boot(get_absolute_time());

    garbage_queue = 0;
    song_paused = false;

    //clear active and ghost pieces
    memset(&active_piece, 0, sizeof(active_piece));
    memset(&ghost_piece, 0, sizeof(ghost_piece));

    active_piece.shape = INACTIVE;
    held_piece_shape = INACTIVE;
    hold_avail = true;

    //set up random bag
    rand_bag_loc = 0;
    gen_rand_bag(false);
    gen_rand_bag(true);

    cur_phase = GENERATION;

    generation_timer_flag = -1;
    memset(&generation_timer, 0, sizeof(generation_timer));

    gravity_armed = false;
    soft_drop_active = false;

    lock_timer_flag = -1;
    memset(&lock_timer, 0, sizeof(lock_timer));
    lock_reset_count = 0;
    lowest_height_reached = M_HEIGHT;

    total_lines_sent = 0;
    total_lines_rcvd = 0;

    back_to_back_active = false;
    combo_counter = -1;

    mp_pause_received = 0;
    pieces_spawned = 0;
    pieces_locked = 0;
}

//check if current piece is colliding with blocks on playfield
//returns true if colliding or out of bounds
bool is_colliding(bool ghost) {
    Piece cur_piece = ghost ? ghost_piece : active_piece;

    for (int y = 0; y < cur_piece.size; y++) {
        for (int x = 0; x < cur_piece.size; x++) {
            //check every active block in piece mask
            if (cur_piece.mask[y * cur_piece.size + x]) {
                //check for oob
                if (cur_piece.x + x < 0 || cur_piece.x + x >= M_WIDTH || cur_piece.y + y < 0 || cur_piece.y + y >= M_HEIGHT)
                    return true;

                //check for collision
                if (matrix[cur_piece.y + y][cur_piece.x + x] != EMPTY)
                    return true;
            }
        }
    }

    return false;
}

//lowest matrix row occupied by the active piece
//(the piece's y is its mask origin, which shifts relative to the blocks when rotating)
int piece_bottom_row() {
    for (int y = 0; y < active_piece.size; y++) {
        for (int x = 0; x < active_piece.size; x++) {
            if (active_piece.mask[y * active_piece.size + x]) return active_piece.y + y;
        }
    }

    return active_piece.y;
}

//locks location of the piece and adds to playfield
void lock_piece() {
    for (int y = 0; y < active_piece.size; y++) {
        for (int x = 0; x < active_piece.size; x++) {
            if (active_piece.mask[y * active_piece.size + x]) {
                matrix[active_piece.y + y][active_piece.x + x] = active_piece.shape;
            }
        }
    }

    //game over check
    //only game over if every block in piece is oob
    if (active_piece.y >= 20 - active_piece.size) {
        bool oob = true;

        for (int y = 0; y < active_piece.size; y++) {
            for (int x = 0; x < active_piece.size; x++) {
                if (active_piece.mask[y * active_piece.size + x]) {
                    if (active_piece.y + y < 20) {
                        oob = false;
                        goto nested_break;
                    }
                }
            }
        }
        nested_break:

        if (oob) game_over = 1;
    }

    play_audio(PIECE_LOCK_SFX, true);
}

//generates number between 0..max-1
uint32_t get_rand_32_uniform_scaled(uint32_t max) {
    uint32_t j;
    uint32_t limit = UINT32_MAX - (UINT32_MAX % max);

    do {
        j = get_rand_32();
    } while (j >= limit);

    j %= max;

    return j;
}

//generates random bag of tetriminos
void gen_rand_bag(bool second_half) {
    int *arr = &rand_bag[second_half ? 7 : 0];

    if (demo_mode) {
        for (int i = 0; i < 7; i++) arr[i] = demo_next_piece();
        return;
    }

    //fill array with numbers 0-6
    for (int i = 0; i < 7; i++)
        arr[i] = i;

    //Fisher-Yates shuffle (uniform sampling)
    for (int i = 6; i > 0; i--) {
        int j = get_rand_32_uniform_scaled(i + 1);

        int temp = arr[i];
        arr[i] = arr[j];
        arr[j] = temp;
    }
}

int next_from_bag() {
    int shape = rand_bag[rand_bag_loc++];

    //got to end of current bag
    if (rand_bag_loc >= 7) {
        //move second half pieces to first half
        for (int i = 0; i < 7; i++) {
            rand_bag[i] = rand_bag[i+7];
        }

        rand_bag_loc = 0;
        gen_rand_bag(true);
    }

    return shape;
}

//place new tetrimino
//new_shape: INACTIVE = take from bag, otherwise a piece swapped out of hold
void spawn_piece(int new_shape) {
    active_piece.shape = (new_shape == INACTIVE) ? next_from_bag() : new_shape;

    active_piece.rotation = 0;
    active_piece_last_action_was_rotate = false;
    last_kick_index = 0;

    //I piece is 5x5
    if (active_piece.shape == I_PIECE) {
        active_piece.x = 2;
        active_piece.y = 18;
        active_piece.size = 5;
    } else if (active_piece.shape == O_PIECE) {
        active_piece.x = 4;
        active_piece.y = 20;
        active_piece.size = 2;
    } else {
        active_piece.x = 3;
        active_piece.y = 19;
        active_piece.size = 3;
    }

    //get shape mask
    memcpy(active_piece.mask, piece_masks[active_piece.shape], active_piece.size * active_piece.size);

    //block out; only ever set, so a win/quit from the other console isn't overwritten
    if (is_colliding(false)) game_over = 1;

    lowest_height_reached = piece_bottom_row();
    lock_reset_count = 0;
    has_landed = false;
    pieces_spawned++;
}

//move piece left or right
//dir: 0 = left, 1 = right
bool move(bool dir) {
    int x_old = active_piece.x;

    if (dir) active_piece.x++;
    else active_piece.x--;

    if (is_colliding(false)) {
        active_piece.x = x_old;
        return false;
    }

    active_piece_last_action_was_rotate = false;
    play_audio(MOVE_SFX, true);
    return true;
}

//rotate piece
//cw: rotate clockwise
bool rotate(bool cw) {
    if (active_piece.shape == O_PIECE) return false;

    uint8_t mask_old[25];
    int size = active_piece.size;
    memcpy(mask_old, active_piece.mask, sizeof(mask_old));
    memset(active_piece.mask, 0, sizeof(active_piece.mask));

    //perform matrix rotation on piece mask
    for (int y = 0; y < size; y++) {
        for (int x = 0; x < size; x++) {

            uint8_t val = mask_old[y * size + x];
            if (!val) continue;

            //this is flipped from what other sources will say
            //because y=0 is bottom instead of top
            int new_x, new_y;
            if (cw) {
                new_x = y;
                new_y = (size - 1) - x;
            } else {
                new_x = (size - 1) - y;
                new_y = x;
            }

            active_piece.mask[new_y * size + new_x] = val;
        }
    }
    
    int rotation_target = (active_piece.rotation + (cw ? 1 : -1) + 4) % 4;
    int x_old = active_piece.x;
    int y_old = active_piece.y;
    int table_index = active_piece.rotation*2 + cw;

    //try each wall kick in order
    int kick;
    for (kick = 0; kick < 5; kick++) {
        if (active_piece.shape == I_PIECE) {
            active_piece.x = x_old + rotate_offset_data_i_base[table_index][0] + rotate_offset_data_i_arika[table_index][kick][0];
            active_piece.y = y_old + rotate_offset_data_i_base[table_index][1] + rotate_offset_data_i_arika[table_index][kick][1];
        } else {
            active_piece.x = x_old + rotate_offset_data[active_piece.rotation][kick][0] - rotate_offset_data[rotation_target][kick][0];
            active_piece.y = y_old + rotate_offset_data[active_piece.rotation][kick][1] - rotate_offset_data[rotation_target][kick][1];
        }

        if (!is_colliding(false)) break;
    }

    //if nothing worked, undo
    if (kick == 5) {
        active_piece.x = x_old;
        active_piece.y = y_old;
        memcpy(active_piece.mask, mask_old, sizeof(active_piece.mask));
        return false;
    }

    active_piece.rotation = rotation_target;
    last_kick_index = kick;
    active_piece_last_action_was_rotate = true;

    play_audio(ROTATE_SFX, true);
    return true;
}

static void add_score(uint32_t points) {
    score = score + points > SCORE_MAX ? SCORE_MAX : score + points;
}

bool is_touching_surface() {
    active_piece.y--;
    bool temp = is_colliding(false);
    active_piece.y++;

    return temp;
}

//drop piece instantly
void hard_drop(bool ghost) {
    Piece* piece_sel = ghost ? &ghost_piece : &active_piece;

    if (piece_sel->shape == INACTIVE) return;

    int temp = piece_sel->y;
    while (!is_colliding(ghost)) piece_sel->y--;

    if (temp != piece_sel->y) piece_sel->y++;
    
    if (!ghost) {
        int score_add = 2 * (temp - piece_sel->y);
        if (score_add > 0) {
            add_score(score_add);
            active_piece_last_action_was_rotate = false;
        }
    }
}

//update ghost piece
void update_ghost() {
    ghost_piece = active_piece;
    if (ghost_piece.shape != INACTIVE) ghost_piece.shape = GHOST;
    hard_drop(true);
}

//hold / swap held piece
void hold_piece() {
    if (!hold_avail) return;
    else hold_avail = false;

    play_audio(SWITCH_OPTION_SFX, true);

    int temp = held_piece_shape;
    held_piece_shape = active_piece.shape;

    //if originally held piece is INACTIVE (-1), new piece will come from bag
    active_piece.shape = temp;
}

//shifts every line above `row` by amount
void shift_lines(int row, int amount) {
    if (amount == 0) return;

    //direction matters, avoid overwriting line data
    if (amount > 0) {
        for (int y = M_HEIGHT - 1; y >= row; y--) {
            //avoid out of bounds access
            if ((y - amount >= M_HEIGHT) || (y - amount < 0))
                memset(matrix[y], EMPTY, M_WIDTH);
            else
                memcpy(matrix[y], matrix[y - amount], M_WIDTH);
        }
    } else {
        for (int y = row; y < M_HEIGHT; y++) {
            //avoid out of bounds access
            if ((y - amount >= M_HEIGHT) || (y - amount < 0))
                memset(matrix[y], EMPTY, M_WIDTH);
            else
                memcpy(matrix[y], matrix[y - amount], M_WIDTH);
        }
    }

    //game over check
    //only game over if shift up + piece oob,
    //regardless of whether shift caused piece to be oob
    if (amount > 0) {
        for (int y = 20; y < M_HEIGHT; y++) {
            for (int x = 0; x < M_WIDTH; x++) {
                if (matrix[y][x] != EMPTY) {
                    game_over = 1;
                    goto nested_break;
                }
            }
        }
    }
    nested_break:
    return;

}

//the middle of the piece just locked, in 1/256 px from the matrix's bottom left
static void piece_center(int32_t *cx, int32_t *cy) {
    int32_t sx = 0, sy = 0, n = 0;
    for (int y = 0; y < active_piece.size; y++) {
        for (int x = 0; x < active_piece.size; x++) {
            if (!active_piece.mask[y * active_piece.size + x]) continue;
            sx += 2 * (active_piece.x + x) + 1;
            sy += 2 * (active_piece.y + y) + 1;
            n++;
        }
    }
    *cx = n ? sx * 256 / n : 0;
    *cy = n ? sy * 256 / n : 0;
}

//checks for completed lines and removes them
int check_lines() {
    int32_t burst_x, burst_y;
    piece_center(&burst_x, &burst_y);

    int cleared = 0;
    for (int y = 0; y < M_HEIGHT; y++) {
        int cleared_cnt = 0;

        for (int x = 0; x < M_WIDTH; x++) {
            if (matrix[y][x] == EMPTY)
                break;
            else
                cleared_cnt++;
        }

        //line has been cleared
        if (cleared_cnt == M_WIDTH) {
            if (memchr(matrix[y], GARBAGE, M_WIDTH)) cheese_cleared++;
            //y + cleared: where the row was drawn, before the full rows under it moved it down
            if (clear_effect) burst_row(matrix[y], y + cleared, burst_x, burst_y);
            shift_lines(y, -1);
            //next line was pulled down to current y, don't skip it
            y--;
            cleared++;
        }
    }

    return cleared;
}

//drop piece slowly
//returns number of rows actually dropped
int drop_piece(int drop_count) {
    int dropped = 0;

    while (dropped < drop_count) {
        active_piece.y--;

        if (is_colliding(false)) {
            active_piece.y++;
            break;
        }

        dropped++;
    }

    if (dropped > 0) active_piece_last_action_was_rotate = false;

    //falling below the lowest row yet reached gives a fresh set of lock down moves
    if (piece_bottom_row() < lowest_height_reached) {
        lowest_height_reached = piece_bottom_row();
        lock_reset_count = 0;
        has_landed = false;
    }

    return dropped;
}

//add garbage to matrix
void add_garbage() {
    if (!battle()) return;

    //take the incoming lines in one step: the UART IRQ also changes garbage_queue
    uint32_t irq = save_and_disable_interrupts();
    int incoming = garbage_queue < 0 ? -garbage_queue : 0;
    if (incoming) garbage_queue = 0;
    restore_interrupts(irq);

    if (incoming == 0) return;

    play_audio(GARBAGE_SFX, true);

    //randomly select gap block
    int gap_x = get_rand_32_uniform_scaled(M_WIDTH);

    for (int i = 0; i < incoming; i++) {
        total_lines_rcvd++;

        shift_lines(0, 1);

        //create garbage blocks
        for (int x = 0; x < M_WIDTH; x++) {
            if (x != gap_x) matrix[0][x] = GARBAGE;
        }

        //if garbage covers active piece, push it out of the floor
        if (is_colliding(false)) active_piece.y++;
    }
}

//cheese race and survival: one garbage row pushed in from below. Its hole is never right above the
//one below it, so rows can't be dug through in one straight drop.
static void add_cheese_row() {
    int below = -1;
    if (memchr(matrix[0], GARBAGE, M_WIDTH)) {
        const uint8_t *hole = memchr(matrix[0], EMPTY, M_WIDTH);
        if (hole) below = hole - matrix[0];
    }

    int hole;
    do {
        hole = get_rand_32_uniform_scaled(M_WIDTH);
    } while (hole == below);

    shift_lines(0, 1);
    for (int x = 0; x < M_WIDTH; x++) matrix[0][x] = x == hole ? EMPTY : GARBAGE;

    if (active_piece.shape != INACTIVE && is_colliding(false)) active_piece.y++;
}

static void fill_cheese() {
    while (cheese_added - cheese_cleared < CHEESE_ON_BOARD && cheese_added < cur_lines) {
        add_cheese_row();
        cheese_added++;
    }
}

//reached the goal; in a race the other console has lost, unless it got there first
static void finish() {
    const uint32_t irq = save_and_disable_interrupts();
    const bool first = game_over == 0;
    if (first) game_over = -1;
    restore_interrupts(irq);
    if (first && multiplayer) mp_send_u8(MP_GAME_OVER, mp_over_won);
}

void send_garbage(int amount) {
    if (!battle()) return;

    //cancel incoming lines first, in one step: the UART IRQ also changes garbage_queue
    uint32_t irq = save_and_disable_interrupts();
    garbage_queue += amount;
    int outgoing = garbage_queue > 0 ? garbage_queue : 0;
    if (outgoing) garbage_queue = 0;
    restore_interrupts(irq);

    total_lines_sent += outgoing;

    while (outgoing > 0) {
        int chunk = outgoing < 255 ? outgoing : 255;
        mp_send_u8(MP_LINES, chunk);
        outgoing -= chunk;
    }
}

//callback function for add_repeating_timer calls
bool oneshot_cb(repeating_timer_t *rt) {
    volatile int *flag = (volatile int *) rt->user_data;
    *flag = 1; //fired

    //oneshot
    return false;
}

void cancel_generation_timer() {
    cancel_repeating_timer(&generation_timer);
    generation_timer_flag = -1;
}

void update_generation() {
    //initial hold: the incoming piece goes into hold, not the empty slot
    if (cur_inputs.hold && hold_avail) {
        cancel_generation_timer();
        if (active_piece.shape == INACTIVE) active_piece.shape = next_from_bag();
        hold_piece();
    }

    //arm timer
    if (generation_timer_flag == -1) {
        generation_timer_flag = 0;
        add_repeating_timer_ms(GENERATION_DELAY * 1000, oneshot_cb, (void *)&generation_timer_flag, &generation_timer);
    }

    //timer has fired, now disarm
    if (generation_timer_flag == 1) {
        cancel_generation_timer();

        update_gravity();

        spawn_piece(active_piece.shape);

        //guide says "immediately drops one row" if it has space
        drop_piece(1);

        cur_phase = FALLING;
    }
}

void cancel_gravity() {
    gravity_armed = false;
}

void update_falling() {
    uint64_t now = to_us_since_boot(get_absolute_time());

    //(re)start the drop interval on entry and whenever soft drop is pressed or released
    if (!gravity_armed || cur_inputs.soft_drop != soft_drop_active) {
        gravity_armed = true;
        soft_drop_active = cur_inputs.soft_drop;
        last_drop_time_us = now;
    }

    //hold piece
    if (cur_inputs.hold && hold_avail) {
        cancel_gravity();
        hold_piece();
        cur_inputs.hold = false; //consume
        cur_phase = GENERATION;
        return;
    }
    
    //hard drop
    if (cur_inputs.hard_drop) {
        cancel_gravity();
        hard_drop(false);
        cur_inputs.hard_drop = false; //consume
        cur_phase = CLEAR;
        return;
    }

    //movement
    //once landed, moves in the air (e.g. after being lifted by a kick) use up lock down moves too
    if (cur_inputs.left || cur_inputs.right) {
        if (move(cur_inputs.right) && has_landed) lock_reset_count++;

        //consume
        cur_inputs.left = false;
        cur_inputs.right = false;
    }

    //rotation
    if (cur_inputs.rot_left || cur_inputs.rot_right) {
        //cw = true for rightwards rot
        if (rotate(cur_inputs.rot_right) && has_landed) lock_reset_count++;

        //consume
        cur_inputs.rot_left = false;
        cur_inputs.rot_right = false;
    }

    //perform inputs before applying gravity so game feels more responsive
    uint64_t interval_us = gravity * 1000000 / (soft_drop_active ? GRAVITY_SOFT_MULT : 1);
    if (interval_us < 1) interval_us = 1;

    uint64_t elapsed_us = now - last_drop_time_us;
    if (elapsed_us >= interval_us) {
        uint64_t steps = elapsed_us / interval_us;
        last_drop_time_us += steps * interval_us;

        int dropped = drop_piece(steps > M_HEIGHT ? M_HEIGHT : (int)steps);

        if (soft_drop_active && dropped > 0) {
            add_score(dropped);
            play_audio(SOFT_DROP_SFX, true);
        }
    }

    //check if touching surface
    if (is_touching_surface()) {
        cancel_gravity();
        has_landed = true;
        //out of lock down moves: lock on the first surface touched
        cur_phase = (lock_reset_count >= LOCK_RESET_LIMIT) ? CLEAR : LOCK;
        play_audio(TOUCH_SURFACE_SFX, true);
    }
}

void cancel_lock_timer() {
    cancel_repeating_timer(&lock_timer);
    lock_timer_flag = -1;
}

void reset_lock_timer() {
    cancel_repeating_timer(&lock_timer);
    add_repeating_timer_ms(LOCK_DOWN_TIMER * 1000, oneshot_cb, (void *)&lock_timer_flag, &lock_timer);
    lock_timer_flag = 0;
}

void update_lock() {
    //arm timer
    if (lock_timer_flag == -1) {
        add_repeating_timer_ms(LOCK_DOWN_TIMER * 1000, oneshot_cb, (void *)&lock_timer_flag, &lock_timer);
        lock_timer_flag = 0;
    }

    //timer has fired
    if (lock_timer_flag == 1) {
        cancel_lock_timer();
        cur_phase = CLEAR;
        return;
    }

    //hold piece
    if (cur_inputs.hold && hold_avail) {
        cancel_lock_timer();
        hold_piece();
        cur_inputs.hold = false; //consume
        cur_phase = GENERATION;
        return;
    }

    //hard drop
    if (cur_inputs.hard_drop) {
        cancel_lock_timer();
        hard_drop(false);
        cur_inputs.hard_drop = false; //consume
        cur_phase = CLEAR;
        return;
    }

    //movement or rotation
    if (cur_inputs.left || cur_inputs.right || cur_inputs.rot_left || cur_inputs.rot_right) {
        int moves = 0;

        if (cur_inputs.left || cur_inputs.right) {
            moves += move(cur_inputs.right);
        }

        if (cur_inputs.rot_left || cur_inputs.rot_right) {
            moves += rotate(cur_inputs.rot_right);
        }

        //consume movement input so we arent trapped in inf loop
        cur_inputs.left = false;
        cur_inputs.right = false;
        cur_inputs.rot_left = false;
        cur_inputs.rot_right = false;

        if (moves == 0) return;

        lock_reset_count += moves;

        //if space to fall, go to falling phase
        if (!is_touching_surface()) {
            cancel_lock_timer();
            cur_phase = FALLING;
            return;
        }

        //out of lock down moves: lock immediately, otherwise reset lock
        if (lock_reset_count >= LOCK_RESET_LIMIT) {
            cancel_lock_timer();
            cur_phase = CLEAR;
        } else {
            reset_lock_timer();
        }
    }
}

bool perfect_clear_check() {
    for (int y = 0; y < 4; y++) {
        for (int x = 0; x < M_WIDTH; x++) {
            if (matrix[y][x] != EMPTY) return false;
        }
    }
    return true;
}

void calculate_level() {
    int offset;

    if (cur_mode == MODE_BATTLE) {
        if (cur_level_timer <= 0 || cur_level_timer >= LEVEL_TIMER_OFF) return;

        if (cur_level <= 1) offset = 0;
        else offset = cur_level - 1;

        level = get_game_time() / 1000 / cur_level_timer + 1 + offset;

    } else if (cur_mode == MODE_CLASSIC || cur_mode == MODE_BLITZ) {
        if (cur_level <= 1) offset = 0;
        else offset = (cur_level - 1) * FIXED_LINES_PER_LEVEL;

        level = (total_lines_cleared + offset) / FIXED_LINES_PER_LEVEL + 1;
    } else {
        return;  //the other modes keep their starting gravity
    }

    if (level > MAX_LEVEL) level = MAX_LEVEL;
    if (level < 1) level = 1;
}

static bool cell_occupied(int x, int y) {
    return x < 0 || x >= M_WIDTH || y < 0 || y >= M_HEIGHT || matrix[y][x] != EMPTY;
}

//returns 0 = not a T-Spin, 1 = mini T-Spin, 2 = full T-Spin
int detect_tspin() {
    //corners clockwise from top left, so the two in front of pointing direction d are d and d+1
    static const int8_t corner_offsets[4][2] = {{-1, 1}, {1, 1}, {1, -1}, {-1, -1}};

    if (active_piece.shape != T_PIECE || !active_piece_last_action_was_rotate) return 0;

    int cx = active_piece.x + 1;
    int cy = active_piece.y + 1;

    //rotation state is the pointing direction: 0 = up, 1 = right, 2 = down, 3 = left
    int dir = active_piece.rotation;

    bool occupied[4];
    for (int i = 0; i < 4; i++) {
        occupied[i] = cell_occupied(cx + corner_offsets[i][0], cy + corner_offsets[i][1]);
    }

    int front = occupied[dir] + occupied[(dir + 1) % 4];
    int back = occupied[(dir + 2) % 4] + occupied[(dir + 3) % 4];

    if (front + back < 3) return 0;

    //the last kick test upgrades a mini to a full T-spin
    if (front == 2 || last_kick_index == 4) return 2;

    return 1;
}

void update_clear() {
    lock_piece();

    //before check_lines, which moves the rows around where the T landed
    int tspin_type = detect_tspin(); //0 not tspin, 1 mini, 2 full

    int cleared = check_lines();
    total_lines_cleared += cleared;

    if (cleared >= 4) play_audio(CLEAR4_SFX, true);
    else if (tspin_type > 0 && cleared > 0) play_audio(SELECT_OPTION_SFX, true);
    else if (cleared > 0) play_audio(CLEAR_SFX, true);

    //score and garbage calculation
    uint32_t base_score = 0;
    int lines_to_send = 0;
    bool qualifies_for_b2b = false;
    bool b2b_bonus = false;

    if (tspin_type > 0) {
        //T-Spin family
        if (tspin_type == 1) {
            //mini t-spin
            if (cleared == 0) {
                base_score = 100 * level; //mini no-line
                lines_to_send = 0;
                //mini no-line does not start B2B and does not get B2B bonus
                qualifies_for_b2b = false;
            } else if (cleared == 1) {
                base_score = 200 * level; //mini single
                lines_to_send = 0;
                qualifies_for_b2b = true;
            } else if (cleared == 2) {
                base_score = 400 * level;
                lines_to_send = 1;
                qualifies_for_b2b = true;
            } else {
                //unlikely: mini with >2 lines, treat as full t-spin line clear
                base_score = 1600 * level;
                lines_to_send = 6;
                qualifies_for_b2b = true;
            }
        } else {
            //full T-Spin
            if (cleared == 0) {
                base_score = 400 * level;
                lines_to_send = 0;
                qualifies_for_b2b = false;
            } else if (cleared == 1) {
                base_score = 800 * level;
                lines_to_send = 2;
                qualifies_for_b2b = true;
            } else if (cleared == 2) {
                base_score = 1200 * level;
                lines_to_send = 4;
                qualifies_for_b2b = true;
            } else if (cleared == 3) {
                base_score = 1600 * level;
                lines_to_send = 6;
                qualifies_for_b2b = true;
            }
        }
    } else {
        //not a T-Spin; handle normal line clears
        switch (cleared) {
            case 1:
                base_score = 100 * level;
                lines_to_send = 0;
                break;
            case 2:
                base_score = 300 * level;
                lines_to_send = 1;
                break;
            case 3:
                base_score = 500 * level;
                lines_to_send = 2;
                break;
            case 4:
                base_score = 800 * level;
                lines_to_send = 4;
                qualifies_for_b2b = true;
                break;
        }
    }

    //incoming garbage rises on any lock that clears no lines, T-spins included
    if (cleared == 0) add_garbage();

    //combo handling
    if (cleared > 0) {
        if (combo_counter == -1) combo_counter = 0;
        else combo_counter++;

        //if combo streak > 0 (i.e., second consecutive clear), award combo garbage and a small combo score
        if (combo_counter > 0) {
            //send combo lines to opponent
            if (multiplayer) lines_to_send += combo_counter;
            //add combo score: small bonus per combo (tunable)
            add_score(50 * level * combo_counter);
        }
    } else {
        //reset combo streak on no line clear
        combo_counter = -1;
    }

    //back-to-back handling: if action qualifies and previous b2b active then apply bonus
    if (qualifies_for_b2b) {
        if (back_to_back_active) {
            b2b_bonus = true;
            //back-to-back bonus = +50% action total
            //we'll add base_score/2 extra (integer math)
            uint32_t b2b_bonus = base_score / 2;
            base_score += b2b_bonus;
            //send +1 extra garbage for back-to-back in multiplayer
            if (multiplayer) {
                lines_to_send += 1;

                if (tspin_type == 2 && cleared == 2) lines_to_send += 1;
                if (tspin_type == 2 && cleared == 3) lines_to_send += 2;
                if (cleared == 4) lines_to_send += 1;
            }
        }
        //set/continue back-to-back active
        back_to_back_active = true;
    } else if (cleared > 0) {
        //only a single, double or triple without a t-spin breaks b2b
        back_to_back_active = false;
    }

    const bool perfect = cleared > 0 && perfect_clear_check();
    if (demo_mode && cleared > 0) show_clear_caption(cleared, tspin_type, b2b_bonus, combo_counter, perfect);
    pieces_locked++;

    //perfect clear -> award 10 lines to opponent (send), not add_garbage
    if (perfect_clear_check()) {
        lines_to_send = 10;

        switch (cleared) {
            case 1:
                base_score += 800 * level;
                break;
            case 2:
                base_score += 1200 * level;
                break;
            case 3:
                base_score += 1800 * level;
                break;
            case 4:
                base_score += 2000 * level;
                break;
        }
    }

    //apply calculated score and send garbage if multiplayer
    add_score(base_score);

    if (lines_to_send > 0) send_garbage(lines_to_send);

    calculate_level();

    hold_avail = true;
    active_piece.shape = INACTIVE;
    cur_phase = GENERATION;

    if (cur_mode == MODE_SPRINT && total_lines_cleared >= cur_lines) finish();
    if (cur_mode == MODE_CHEESE) {
        if (cheese_cleared >= cur_lines) finish();
        else fill_cheese();
    }
}

void update_game() {

    GamePhase prev_phase;

    do {
        prev_phase = cur_phase;

        switch (cur_phase) {
            case GENERATION:
                update_generation();
                break;
            case FALLING:
                update_falling();
                break;
            case LOCK:
                update_lock();
                break;
            case CLEAR:
                update_clear();
                break;
        }
        
    } while (prev_phase != cur_phase);
    //can continue when phase stays the same

    update_ghost();

};

void pause_game() {
    //pause init
    if (!game_paused) {
        game_paused = true;

        cur_inputs.pause = false;

        if (multiplayer) {
            if (mp_pause_received == 0) mp_send_u8(MP_PAUSE, true);
            mp_pause_received = 0;
        }

        game_paused_time = to_ms_since_boot(get_absolute_time());

        play_audio(PAUSE_SFX, true);
        song_paused = true;

        cancel_generation_timer();
        cancel_gravity();
        cancel_lock_timer();

        cur_sel = 0;
    }

    render_frame();

    if (game_connected) {
        //resume, restart (singleplayer), quit
        const int NUM_OPTS = multiplayer ? 2 : 3;
        const int quit_sel = NUM_OPTS - 1;
        bool can_resume = to_ms_since_boot(get_absolute_time()) - game_paused_time >= PAUSE_RESUME_DELAY_MS;
        if (cur_inputs.up) {
            cur_sel = (cur_sel - 1 + NUM_OPTS) % NUM_OPTS;
            play_audio(SWITCH_OPTION_SFX, true);
        }

        if (cur_inputs.down) {
            cur_sel = (cur_sel + 1 + NUM_OPTS) % NUM_OPTS;
            play_audio(SWITCH_OPTION_SFX, true);
        }

        if ((cur_inputs.pause || cur_inputs.b) && can_resume) {
            //consume
            cur_inputs.pause = false;
            cur_inputs.rot_left = false;
            cur_inputs.b = false;
            game_paused = false;
        }

        if (cur_inputs.a) {      
            if (cur_sel == 0 && can_resume) {
                //consume
                cur_inputs.a = false;
                cur_inputs.rot_right = false;
                game_paused = false;
            }

            if (cur_sel == quit_sel) {
                play_audio(SELECT_OPTION_SFX, true);
                if (multiplayer) mp_send_u8(MP_GAME_OVER, mp_over_quit);
                game_over = 2;
                game_paused = false;
            } else if (cur_sel == 1) {
                play_audio(SELECT_OPTION_SFX, true);
                game_over = 3;
                game_paused = false;
            }
        }

        if (multiplayer && mp_pause_received == -1) {
            game_paused = false;
        }

        render_pause(cur_sel, !multiplayer);
    }

    if (!game_connected) {
        cur_sel = 0;

        if (raw_inputs.up && raw_inputs.b) {
            play_audio(SELECT_OPTION_SFX, true);
            if (multiplayer) mp_send_u8(MP_GAME_OVER, mp_over_quit);
            game_over = 2;
        }

        render_disconnected();
    }
}

//3, 2, 1 a second apart, then the start a second after the 1
static void countdown() {
    const uint32_t start = to_ms_since_boot(get_absolute_time());
    for (int n = 3; n >= 1; n--) {
        play_audio(MOVE_SFX, true);
        while (to_ms_since_boot(get_absolute_time()) - start < (uint32_t)(4 - n) * COUNTDOWN_STEP_MS) {
            render_countdown(n);
            wait_and_push_frame();
        }
    }
}

//blitz's time limit, survival's rising garbage
static void mode_tick() {
    if (cur_mode == MODE_BATTLE) return;
    const uint32_t t = get_game_time();

    if (cur_mode == MODE_BLITZ && t >= BLITZ_MS && !blitz_time_up) {
        blitz_time_up = true;
        final_time_ms = BLITZ_MS;
        final_time_set = true;
        const uint32_t irq = save_and_disable_interrupts();
        if (game_over == 0) game_over = -1;
        restore_interrupts(irq);
        if (multiplayer) mp_send(MP_FINAL, &score, sizeof(score));
    }

    if (cur_mode == MODE_SURVIVAL) {
        while (t >= next_rise_ms && !game_over) {
            add_cheese_row();
            rows_risen++;
            const int gap = SURVIVAL_FIRST_MS - rows_risen * SURVIVAL_STEP_MS;
            next_rise_ms += gap > SURVIVAL_MIN_MS ? gap : SURVIVAL_MIN_MS;
            play_audio(GARBAGE_SFX, true);
        }
    }
}

void game_loop() {
    play_audio(SILENCE_SONG, false);
    reset_game();
    if (!multiplayer && cur_mode == MODE_CHEESE) fill_cheese();

    if (multiplayer) mp_drain_rx();

    render_frame();
    fade(250, 1);
    sleep_ms(100);

    play_audio(GAME_START_SFX, true);
    if (multiplayer) {
        sleep_ms(GAME_START_JINGLE_MS);
    } else {
        //select skips the jingle
        uint32_t jingle_start_ms = to_ms_since_boot(get_absolute_time());
        while (to_ms_since_boot(get_absolute_time()) - jingle_start_ms < GAME_START_JINGLE_MS) {
            get_inputs();
            if (cur_inputs.select) {
                play_audio(SILENCE_SFX, true);
                break;
            }
            sleep_ms(1);
        }
    }

    if (mode_info[cur_mode].timed) countdown();

    game_start_time = to_ms_since_boot(get_absolute_time());
    level = cur_level;

    game_connected = true;
    if (multiplayer) {
        mp_game_conn_received = true;
    }

    in_game = true;
    sleep_ms(50);

    uint32_t last_conn_check_ms = to_ms_since_boot(get_absolute_time());
    uint32_t last_ping_ms = last_conn_check_ms - PING_INTERVAL_MS;  //ping on the first frame

    play_audio(CHOSEN_SONG, false);

    while (game_over == 0) {
        get_inputs();

        //game connection check: disconnected if no ping arrived during the last window
        if (multiplayer) {
            uint32_t now_ms = to_ms_since_boot(get_absolute_time());

            if (now_ms - last_ping_ms >= PING_INTERVAL_MS) {
                mp_send_u8(MP_PING, mp_ping_game);
                last_ping_ms = now_ms;
            }

            if (now_ms - last_conn_check_ms >= DISCONNECT_CHECK_MS) {
                game_connected = mp_game_conn_received;
                mp_game_conn_received = false;
                last_conn_check_ms = now_ms;
            }
        }

        //pause logic
        if (game_paused || cur_inputs.pause || mp_pause_received == 1 || !game_connected) {
            pause_game();

            if (game_over) break;

            //if game just unpaused, deinit pause
            if (!game_paused) {
                if (multiplayer) {
                    if (mp_pause_received == 0) mp_send_u8(MP_PAUSE, false);
                    mp_pause_received = 0;
                }

                game_start_time += to_ms_since_boot(get_absolute_time()) - game_paused_time;
                song_paused = false;
            }
            
        }

        if (!game_paused) {
            mode_tick();
            if (!game_over) update_game();

            //zen: topping out clears the board instead
            if (game_over == 1 && !multiplayer && cur_mode == MODE_ZEN) {
                memset(matrix, EMPTY, sizeof(matrix));
                game_over = 0;
                play_audio(CLEAR4_SFX, true);
            }

            if (game_over && !final_time_set) {
                final_time_ms = get_game_time();
                final_time_set = true;
            }

            render_frame();
        }

        wait_and_push_frame();
    }

    //game over
    //send the result before clearing in_game: pings arriving after that get a quit reply,
    //which must reach the other console after the result
    if (game_over == 1 && multiplayer) mp_send_u8(MP_GAME_OVER, mp_over_lost);

    //multiplayer blitz: both time up, the higher score wins. No final score means the other console
    //topped out first.
    if (multiplayer && blitz_time_up && game_over == -1) {
        const uint32_t wait_start = to_ms_since_boot(get_absolute_time());
        while (!mp_peer_final_heard && game_over == -1 &&
               to_ms_since_boot(get_absolute_time()) - wait_start < BLITZ_RESULT_WAIT_MS) {
            wait_and_push_frame();
        }
        if (mp_peer_final_heard && game_over == -1) {
            if (mp_peer_final_score > score) game_over = 1;
            else if (mp_peer_final_score == score) game_over = 4;
        }
    }

    //sprint race: the other console's finish, sent before it heard this one's, makes a tie
    if (multiplayer && cur_mode == MODE_SPRINT && game_over == -1) {
        const uint32_t wait_start = to_ms_since_boot(get_absolute_time());
        while (game_over == -1 && to_ms_since_boot(get_absolute_time()) - wait_start < SPRINT_TIE_WAIT_MS) {
            wait_and_push_frame();
        }
    }

    in_game = false;
    cancel_generation_timer();
    cancel_gravity();
    cancel_lock_timer();
    mp_pause_received = 0;
    //stop the game's song before unmuting it, or quitting from pause plays a moment of it
    play_audio(SILENCE_SONG, false);
    song_paused = false;

    if (!final_time_set) final_time_ms = get_game_time();

    if (game_over == 1) {
        play_audio(GAME_OVER_SFX, true);
        memset(matrix, Z_PIECE, sizeof(matrix));
    }

    if (game_over == -1) {
        play_audio(GAME_WIN_SFX, true);
        memset(matrix, S_PIECE, sizeof(matrix));
    }

    if (game_over == 4) {
        play_audio(STAGE_CLEAR_SFX, true);
        memset(matrix, O_PIECE, sizeof(matrix));
    }

    if (game_over == 2 || game_over == 3) {
        cur_screen = game_over == 3 ? game_screen : title_screen;
        return;
    }

    active_piece.shape = INACTIVE;
    ghost_piece.shape = INACTIVE;

    game_paused_time = to_ms_since_boot(get_absolute_time());
    render_frame();
    wait_and_push_frame();
    sleep_ms(1500);

    game_start_time += to_ms_since_boot(get_absolute_time()) - game_paused_time;
    render_frame();

    cur_screen = game_over_screen;
}

#define DEMO_END_MS 3000   //on the perfect clear, then it starts over
#define DEMO_FADE_MS 400

//the idle demo: the planned game through the real one, over and over, until stop() says so. It's
//called each frame right after the buttons are read.
void demo_play(bool (*stop)(void)) {
    multiplayer = false;
    cur_mode = MODE_ZEN;
    cur_level = cur_gravity = DEMO_GRAVITY;
    demo_mode = true;
    input_virtual(true);

    //it ends on a perfect clear, so it starts over without a fade
    for (bool first = true;; first = false) {
        cancel_generation_timer();
        cancel_lock_timer();
        demo_restart();
        reset_game();
        held_piece_shape = demo_start_hold();
        render_frame();
        if (first) fade(DEMO_FADE_MS, 1);

        uint32_t done_ms = 0;
        while (!game_over) {
            demo_press();
            get_inputs();
            if (stop()) goto stopped;

            //on the last placement it stops there: the next piece doesn't come out
            if (!demo_done()) update_game();
            render_frame();
            wait_and_push_frame();

            const uint32_t now = to_ms_since_boot(get_absolute_time());
            if (demo_done() && !done_ms) done_ms = now;
            if (done_ms && now - done_ms >= DEMO_END_MS) break;
        }
    }

stopped:
    cancel_generation_timer();
    cancel_gravity();
    cancel_lock_timer();
    input_virtual(false);
    get_inputs();  //the press that stopped it is used up here
    demo_mode = false;
    game_over = 0;
}
