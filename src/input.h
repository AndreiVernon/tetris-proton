#ifndef __INPUT_H__
#define __INPUT_H__

typedef struct {
    bool up, down, left, right;
    bool a, b;
    bool select, start;
} RawInputState;

typedef struct {
    bool left, right;
    bool rot_left, rot_right;
    bool soft_drop, hard_drop;
    bool hold, pause;

    bool up, down, left_edge, right_edge, a, b, select, start; //for menus
    bool up_repeat, down_repeat;  //on the press, then repeating while held
    bool up_scroll, down_scroll;  //the same, but faster once held for 3 s
} InputState;

#define HARD_DROP_DIR_DEF 1  //0 = down, 1 = up
extern bool hard_drop_dir;

extern RawInputState raw_inputs;
extern InputState cur_inputs;

void init_inputs();
void get_inputs();

#endif