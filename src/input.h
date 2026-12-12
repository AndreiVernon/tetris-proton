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

//button bits, as the controller sends them
#define BUTTON_A      (1u << 0)
#define BUTTON_B      (1u << 1)
#define BUTTON_SELECT (1u << 2)
#define BUTTON_START  (1u << 3)
#define BUTTON_UP     (1u << 4)
#define BUTTON_DOWN   (1u << 5)
#define BUTTON_LEFT   (1u << 6)
#define BUTTON_RIGHT  (1u << 7)

//on: get_inputs plays the buttons given here instead of the controller's (the idle demo)
void input_virtual(bool on);
void input_virtual_buttons(uint8_t buttons);
//the controller itself, as of the last get_inputs, virtual buttons or not
bool input_controller_pressed();

#endif