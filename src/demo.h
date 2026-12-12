#ifndef __DEMO_H__
#define __DEMO_H__

#include "pico/stdlib.h"

#define DEMO_GRAVITY 12

//the idle demo's player: presses buttons to play tools/demo_gen.py's plan through the real game

//from the first placement
void demo_restart();
//the next piece of the planned sequence, for the bag
int demo_next_piece();
//in hold from the start: the end leaves the same piece there, so it loops seamlessly
int demo_start_hold();
//this frame's buttons, from the plan and where the game is; before get_inputs
void demo_press();
//every placement is down
bool demo_done();

#endif
