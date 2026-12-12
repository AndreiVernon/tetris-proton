#include "pico/stdlib.h"
#include <string.h>
#include "input.h"
#include "board.h"

//controller read timing, ~19 us per read. The NES uses 12 and 6 (~110 us); the 4021 shift
//register needs well under 1 us even at 3.3 V, the margin is for the cable. Raise if buttons misread.
//12 and 6 = exact NES timing
#define LATCH_US 2
#define HALF_CLOCK_US 1

//after a button changes, further changes to it are ignored this long so contact bounce can't
//register as extra presses. The first change still counts right away, so this adds no lag.
#define DEBOUNCE_US 8000ULL

//das timings in microseconds
#define DAS_US 166667ULL  //10 frames at 60 fps
#define ARR_US 33333ULL   //2 frames

#define MENU_DELAY_US 300000ULL
#define MENU_REPEAT_US 70000ULL
//long lists: held this long, the repeat speeds up
#define SCROLL_FAST_AFTER_US 3000000ULL
#define SCROLL_FAST_US 20000ULL

RawInputState raw_inputs = {0};
InputState cur_inputs = {0};

bool hard_drop_dir = HARD_DROP_DIR_DEF;

//debounced buttons, bit i = button i in shift order (a, b, select, start, up, down, left, right)
static uint8_t stable_buttons;
static uint64_t changed_at[8];

static uint64_t left_next_move, right_next_move;  //0 while released
static uint64_t up_next_repeat, down_next_repeat;
static uint64_t up_next_scroll, down_next_scroll, up_held_since, down_held_since;
static bool last_pressed_dir; //0 = left, 1 = right
static uint8_t up_buf, down_buf, left_edge_buf, right_edge_buf, a_buf, b_buf, start_buf, select_buf;

void init_inputs() {
    memset(&raw_inputs, 0, sizeof(raw_inputs));
    memset(&cur_inputs, 0, sizeof(cur_inputs));

    stable_buttons = 0;
    memset(changed_at, 0, sizeof(changed_at));
    left_next_move = right_next_move = 0ULL;
    up_next_repeat = down_next_repeat = 0ULL;
    up_next_scroll = down_next_scroll = up_held_since = down_held_since = 0ULL;
    last_pressed_dir = false;
    up_buf = down_buf = left_edge_buf = right_edge_buf = a_buf = b_buf = start_buf = select_buf = 0;

    gpio_init(board.nes_clk);
    gpio_set_dir(board.nes_clk, GPIO_OUT);
    gpio_init(board.nes_lat);
    gpio_set_dir(board.nes_lat, GPIO_OUT);
    gpio_init(board.nes_d0);
    gpio_set_dir(board.nes_d0, GPIO_IN);
    gpio_pull_up(board.nes_d0);  //a loose data wire reads as nothing pressed instead of noise
}

//one controller read, bit i = button i in shift order, 1 = pressed
static uint8_t read_controller() {
    gpio_put(board.nes_lat, 1);
    busy_wait_us_32(LATCH_US);
    gpio_put(board.nes_lat, 0);
    busy_wait_us_32(HALF_CLOCK_US);

    uint8_t bits = 0;
    for (int i = 0; i < 8; i++) {
        if (!gpio_get(board.nes_d0)) bits |= 1u << i;
        gpio_put(board.nes_clk, 1);
        busy_wait_us_32(HALF_CLOCK_US);
        gpio_put(board.nes_clk, 0);
        busy_wait_us_32(HALF_CLOCK_US);
    }
    return bits;
}

static uint8_t debounce(uint8_t sample, uint64_t now) {
    for (int i = 0; i < 8; i++) {
        uint8_t bit = 1u << i;
        if (((sample ^ stable_buttons) & bit) && now - changed_at[i] >= DEBOUNCE_US) {
            stable_buttons ^= bit;
            changed_at[i] = now;
        }
    }
    return stable_buttons;
}

static inline bool edge_activated_u8(uint8_t buf) {
    //bit1 = previous, bit0 = current

    //00 - do nothing
    //01 - just pressed, activate input
    //11 - being held, do nothing
    //10 - just let go, do nothing

    return (buf & 0b11u) == 0b01u;
}

//true on the press, then every `rate` once held for `delay`
static bool repeat_fires(bool pressed, uint64_t *next, uint64_t delay, uint64_t rate, uint64_t now) {
    if (!pressed) {
        *next = 0ULL;
        return false;
    }

    if (*next == 0ULL) {
        *next = now + delay;
        return true;
    }

    if (now < *next) return false;

    //fixed schedule, so the frame rate doesn't stretch the repeat rate; after a stall, start over from now
    *next += rate;
    if (*next <= now) *next = now + rate;
    return true;
}

static bool scroll_fires(bool pressed, uint64_t *next, uint64_t *held_since, uint64_t now) {
    if (pressed && *next == 0ULL) *held_since = now;
    const uint64_t rate = pressed && now - *held_since >= SCROLL_FAST_AFTER_US ? SCROLL_FAST_US : MENU_REPEAT_US;
    return repeat_fires(pressed, next, MENU_DELAY_US, rate, now);
}

//dir: 0 = left, 1 = right
static bool das_should_move(bool pressed, uint64_t *next_move, bool dir, uint64_t now) {
    if (pressed && *next_move == 0ULL) last_pressed_dir = dir;
    return repeat_fires(pressed, next_move, DAS_US, ARR_US, now);
}

static bool virtual_on;
static uint8_t virtual_buttons;

void input_virtual(bool on) {
    virtual_on = on;
    virtual_buttons = 0;
}

void input_virtual_buttons(uint8_t buttons) {
    virtual_buttons = buttons;
}

bool input_controller_pressed() {
    return stable_buttons != 0;
}

//three types of input
//1: no processing (just mirror the button state): soft drop
//2: hold and release (only activate after releasing and repressing): rotation, pause, hold, hard drop
//3: DAS (move once on press, wait DAS_US, then move every ARR_US): move left, move right
void get_inputs(void) {
    const uint64_t now = time_us_64();
    const uint8_t real = debounce(read_controller(), now);
    const uint8_t buttons = virtual_on ? virtual_buttons : real;

    raw_inputs.a      = buttons & (1u << 0);
    raw_inputs.b      = buttons & (1u << 1);
    raw_inputs.select = buttons & (1u << 2);
    raw_inputs.start  = buttons & (1u << 3);
    raw_inputs.up     = buttons & (1u << 4);
    raw_inputs.down   = buttons & (1u << 5);
    raw_inputs.left   = buttons & (1u << 6);
    raw_inputs.right  = buttons & (1u << 7);

    //no processing
    cur_inputs.soft_drop = raw_inputs.up;

    //hold and release
    up_buf         = ((up_buf         << 1) | raw_inputs.up)     & 0b11;
    down_buf       = ((down_buf       << 1) | raw_inputs.down)   & 0b11;
    left_edge_buf  = ((left_edge_buf  << 1) | raw_inputs.left)   & 0b11;
    right_edge_buf = ((right_edge_buf << 1) | raw_inputs.right)  & 0b11;
    a_buf          = ((a_buf          << 1) | raw_inputs.a)      & 0b11;
    b_buf          = ((b_buf          << 1) | raw_inputs.b)      & 0b11;
    start_buf      = ((start_buf      << 1) | raw_inputs.start)  & 0b11;
    select_buf     = ((select_buf     << 1) | raw_inputs.select) & 0b11;

    cur_inputs.rot_left  = edge_activated_u8(b_buf);
    cur_inputs.rot_right = edge_activated_u8(a_buf);
    cur_inputs.hard_drop = edge_activated_u8(down_buf);
    cur_inputs.hold      = edge_activated_u8(start_buf);
    cur_inputs.pause     = edge_activated_u8(select_buf);

    //if both rot_left and rot_right are active, default to left
    if (cur_inputs.rot_left && cur_inputs.rot_right) cur_inputs.rot_right = false;

    //DAS (timer-based)
    cur_inputs.left  = das_should_move(raw_inputs.left,  &left_next_move,  false, now);
    cur_inputs.right = das_should_move(raw_inputs.right, &right_next_move, true,  now);

    //while both directions are held, only the most recently pressed one moves
    if (raw_inputs.left && raw_inputs.right) {
        if (last_pressed_dir) cur_inputs.left = false;
        else cur_inputs.right = false;
    }

    //mirror menu inputs
    cur_inputs.up = edge_activated_u8(up_buf);
    cur_inputs.down = cur_inputs.hard_drop;
    cur_inputs.left_edge = edge_activated_u8(left_edge_buf);
    cur_inputs.right_edge = edge_activated_u8(right_edge_buf);
    cur_inputs.a = cur_inputs.rot_right;
    cur_inputs.b = cur_inputs.rot_left;
    cur_inputs.start = cur_inputs.hold;
    cur_inputs.select = cur_inputs.pause;
    cur_inputs.up_repeat = repeat_fires(raw_inputs.up, &up_next_repeat, MENU_DELAY_US, MENU_REPEAT_US, now);
    cur_inputs.down_repeat = repeat_fires(raw_inputs.down, &down_next_repeat, MENU_DELAY_US, MENU_REPEAT_US, now);
    cur_inputs.up_scroll = scroll_fires(raw_inputs.up, &up_next_scroll, &up_held_since, now);
    cur_inputs.down_scroll = scroll_fires(raw_inputs.down, &down_next_scroll, &down_held_since, now);

    if (hard_drop_dir) {
        //swap hard and soft
        cur_inputs.soft_drop = raw_inputs.down;
        cur_inputs.hard_drop = cur_inputs.up;
    }
}
