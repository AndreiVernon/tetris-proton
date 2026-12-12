#include "pico/stdlib.h"
#include "demo.h"
#include "demo_script.h"
#include "input.h"
#include "tetris.h"

//as tools/demo_gen.py plans them: taps this far apart, the first as soon as a piece appears
#define PACE_MS 50
#define HOLD_GIVE_UP_MS 1500  //a held direction that never gets there (shouldn't happen)

static int piece_pos;
static int step;           //placement being played: the number of pieces locked so far
static const char *next;   //its next input
static bool landed;        //past the '|': each input waits for the piece to be at rest
static int spawns_seen;
static uint32_t next_ms;   //no input before this
static int held_dir;       //-1 left, 1 right, 0 none
static int held_target;    //x to let go at
static uint32_t held_since;
static bool was_resting;
static uint32_t rest_since;

void demo_restart() {
    piece_pos = 0;
    step = -1;
    spawns_seen = pieces_spawned;
    held_dir = 0;
}

int demo_next_piece() {
    const int p = demo_pieces[piece_pos];
    piece_pos = (piece_pos + 1) % DEMO_PIECES;
    return p;
}

int demo_start_hold() {
    return DEMO_HOLD;
}

bool demo_done() {
    return pieces_locked >= DEMO_STEPS;
}

void demo_press() {
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    uint8_t buttons = 0;

    if (pieces_locked != step) {
        step = pieces_locked;
        next = step < DEMO_STEPS ? demo_steps[step] : "";
        landed = false;
        held_dir = 0;
    }
    if (pieces_spawned != spawns_seen) {
        spawns_seen = pieces_spawned;
        next_ms = now;
    }

    const bool active = cur_phase == FALLING || cur_phase == LOCK;
    const bool resting = cur_phase == LOCK;
    if (resting && !was_resting) rest_since = now;
    was_resting = resting;

    if (!active) {
        held_dir = 0;
    } else if (held_dir) {
        //held until it gets there, the game's DAS moving it
        if (active_piece.x == held_target || now - held_since >= HOLD_GIVE_UP_MS) {
            held_dir = 0;
            next_ms = now + PACE_MS;
        } else {
            buttons = held_dir > 0 ? BUTTON_RIGHT : BUTTON_LEFT;
        }
    } else if (*next == '|') {
        if (resting) {
            next++;
            landed = true;
        }
    } else if (*next && now >= next_ms && (!landed || (resting && now - rest_since >= PACE_MS))) {
        const char c = *next;
        if (c == '<' || c == '>') {
            int n = 0;
            while (next[n] == c) n++;
            held_dir = c == '>' ? 1 : -1;
            held_target = active_piece.x + held_dir * n;
            held_since = now;
            next += n;
            buttons = held_dir > 0 ? BUTTON_RIGHT : BUTTON_LEFT;
        } else {
            if (c == 'H') buttons = BUTTON_START;
            if (c == 'c') buttons = BUTTON_A;
            if (c == 'a') buttons = BUTTON_B;
            if (c == 'l') buttons = BUTTON_LEFT;
            if (c == 'r') buttons = BUTTON_RIGHT;
            next++;
            next_ms = now + PACE_MS;
            rest_since = now;  //a landed tap waits for the last one to settle
        }
    }

    input_virtual_buttons(buttons);
}
