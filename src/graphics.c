#include "pico/stdlib.h"
#include "pico/rand.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "graphics.h"
#include "sound.h"
#include "tetris.h"
#include "display.h"
#include "assets.h"
#include "input.h"
#include "scores.h"
#include "main.h"
#include "modes.h"

#define MATRIX_OFFSET_X 11  //how many px from left pieces are drawn
#define MATRIX_OFFSET_Y 18  //how many px from bottom pieces are drawn

#define FRAME_WIDTH PANEL_WIDTH
#define FRAME_HEIGHT PANEL_HEIGHT
#define FONT_HEIGHT 5
#define LETTER_SPACING 1
#define SPACE_WIDTH 1

void set_pixel_color(uint8_t *arr, uint8_t shape_id, bool dim) {
    switch (shape_id) {
        case I_PIECE:
            memcpy(arr, ((uint8_t[3])LIGHT_BLUE), 3);
            break;
        case O_PIECE:
            memcpy(arr, ((uint8_t[3])YELLOW), 3);
            break;
        case S_PIECE:
            memcpy(arr, ((uint8_t[3])GREEN), 3);
            break;
        case Z_PIECE:
            memcpy(arr, ((uint8_t[3])RED), 3);
            break;
        case T_PIECE:
            memcpy(arr, ((uint8_t[3])PURPLE), 3);
            break;
        case L_PIECE:
            memcpy(arr, ((uint8_t[3])ORANGE), 3);
            break;
        case J_PIECE:
            memcpy(arr, ((uint8_t[3])DARK_BLUE), 3);
            break;
        case GARBAGE:
            memcpy(arr, ((uint8_t[3])GREY), 3);
            break;
        case GHOST:
            memcpy(arr, ((uint8_t[3])DARK_GREY), 3);
            break;
        case WALL:
            memcpy(arr, ((uint8_t[3])FULL_WHITE), 3);
            break;
        case OOB:
            memcpy(arr, ((uint8_t[3])DARK_RED), 3);
            break;
        case SELECTED_TEXT:
            memcpy(arr, ((uint8_t[3])WARM_WHITE), 3);
            break;
        default:
            memcpy(arr, ((uint8_t[3])BLACK), 3);
    }

    if (dim) {
        arr[0] *= V;
        arr[1] *= V;
        arr[2] *= V;
    }
}

//coords are for bottom left corner of block
void set_block_color(int frame_y, int frame_x, uint8_t shape_id, bool dim) {
    set_pixel_color(framebuffer[frame_y][frame_x], shape_id, dim);
    set_pixel_color(framebuffer[frame_y][frame_x + 1], shape_id, dim);
    set_pixel_color(framebuffer[frame_y + 1][frame_x], shape_id, dim);
    set_pixel_color(framebuffer[frame_y + 1][frame_x + 1], shape_id, dim);
}

void render_matrix() {
    for (int y = 0; y < M_HEIGHT; y++) {
        for (int x = 0; x < M_WIDTH; x++) {
            if (matrix[y][x] == EMPTY) continue;

            int frame_y = MATRIX_OFFSET_Y + y * 2;
            int frame_x = MATRIX_OFFSET_X + x * 2;

            if (frame_y >= FRAME_HEIGHT || frame_x >= FRAME_WIDTH) continue;

            set_block_color(frame_y, frame_x, matrix[y][x], true);
        }
    }
}

bool clear_effect = CLEAR_EFFECT_DEF;

//line clear bursts: speeds in px/s, gravity in px/s^2
#define BURST_CHANCE 65  //% of a row's blocks that become a pixel
#define BURST_PUSH 60     //away from the piece, random up to this
#define BURST_SPREAD 35   //random sideways speed either way, up to this
#define BURST_POP_MIN -90 //random vertical speed, up is positive
#define BURST_POP_MAX 30
#define BURST_GRAVITY 250
#define BURST_LIFE_MIN_MS 250
#define BURST_LIFE_MAX_MS 600
#define BURST_FADE_MS 100  //the end of a pixel's life it spends fading out
#define BURST_MAX_DT_MS 50
#define BURST_PIXELS 96    //a tetris makes about 28

//positions in 1/256 px from the panel's bottom left, speeds in 1/256 px/s
typedef struct {
    int32_t x, y, vx, vy;
    uint16_t age_ms, life_ms;
    uint8_t shape;
} burst_pixel_t;

static burst_pixel_t bursts[BURST_PIXELS];
static int burst_count;
static uint32_t burst_last_ms;

//lo..hi inclusive
static int32_t rand_range(int32_t lo, int32_t hi) {
    return lo + (int32_t)(get_rand_32() % (uint32_t)(hi - lo + 1));
}

void burst_row(const uint8_t *cells, int row, int32_t origin_x, int32_t origin_y) {
    origin_x += MATRIX_OFFSET_X << 8;
    origin_y += MATRIX_OFFSET_Y << 8;

    for (int x = 0; x < M_WIDTH && burst_count < BURST_PIXELS; x++) {
        if (rand_range(0, 99) >= BURST_CHANCE) continue;

        burst_pixel_t *p = &bursts[burst_count++];
        //anywhere in its block
        p->x = ((MATRIX_OFFSET_X + 2 * x) << 8) + rand_range(0, 511);
        p->y = ((MATRIX_OFFSET_Y + 2 * row) << 8) + rand_range(0, 511);

        int32_t dx = p->x - origin_x, dy = p->y - origin_y;
        const int32_t ax = abs(dx), ay = abs(dy);
        //|(dx, dy)| to within a few %, without a square root
        int32_t len = ax > ay ? ax + ay * 3 / 8 : ay + ax * 3 / 8;
        if (len < 128) {
            //right on the piece: no push, only the spread
            dx = dy = 0;
            len = 1;
        }

        const int32_t push = rand_range(0, BURST_PUSH << 8);
        p->vx = dx * push / len + rand_range(-(BURST_SPREAD << 8), BURST_SPREAD << 8);
        p->vy = dy * push / len + rand_range(BURST_POP_MIN * 256, BURST_POP_MAX * 256);

        p->age_ms = 0;
        p->life_ms = rand_range(BURST_LIFE_MIN_MS, BURST_LIFE_MAX_MS);
        p->shape = cells[x];
    }
}

void clear_bursts() {
    burst_count = 0;
}

//moves the pixels on, unless the game is paused, and draws them over everything
static void render_bursts(bool draw) {
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    int32_t dt = now - burst_last_ms;
    burst_last_ms = now;
    if (dt > BURST_MAX_DT_MS) dt = BURST_MAX_DT_MS;
    if (game_paused) dt = 0;

    for (int i = 0; i < burst_count; i++) {
        burst_pixel_t *p = &bursts[i];
        p->age_ms += dt;
        p->x += p->vx * dt / 1000;
        p->y += p->vy * dt / 1000;
        p->vy -= (BURST_GRAVITY << 8) * dt / 1000;

        const int px = p->x >> 8, py = p->y >> 8;
        if (p->age_ms >= p->life_ms || px < 0 || px >= FRAME_WIDTH || py < 0) {
            *p = bursts[--burst_count];
            i--;
            continue;
        }
        if (!draw || py >= FRAME_HEIGHT) continue;

        uint8_t *rgb = framebuffer[py][px];
        set_pixel_color(rgb, p->shape, false);
        const int left = p->life_ms - p->age_ms;
        if (left < BURST_FADE_MS) {
            for (int c = 0; c < 3; c++) rgb[c] = rgb[c] * left / BURST_FADE_MS;
        }
    }
}

//takes piece and renders from bottom left corner at x_offset, y_offset
//sets color based on cur_piece.shape
void render_piece(Piece cur_piece, int x_offset, int y_offset) {
    //-1 means piece is hidden
    if (cur_piece.shape == INACTIVE) return;

    for (int y = 0; y < cur_piece.size; y++) {
        for (int x = 0; x < cur_piece.size; x++) {
            if (!cur_piece.mask[y * cur_piece.size + x]) continue;

            int frame_y = y_offset + (y + cur_piece.y) * 2;
            int frame_x = x_offset + (x + cur_piece.x) * 2;

            if (frame_y >= FRAME_HEIGHT || frame_x >= FRAME_WIDTH || frame_y < 0 || frame_x < 0) continue;

            set_block_color(frame_y, frame_x, cur_piece.shape, false);
        }
    }
}

//place new tetrimino
void init_piece_render(Piece *new_piece, int new_shape) {

    new_piece->shape = new_shape;
    new_piece->rotation = 0;
    new_piece->x = 0;
    new_piece->y = 0;
    new_piece->size = 0;

    if (new_shape == INACTIVE) return;
    
    if (new_piece->shape == I_PIECE) new_piece->size = 5;
    else if (new_piece->shape == O_PIECE) new_piece->size = 2;
    else new_piece->size = 3;
    
    //get shape mask
    memcpy(new_piece->mask, piece_masks[new_piece->shape], new_piece->size * new_piece->size);
}

void render_hold() {
    if (held_piece_shape == INACTIVE) return;

    Piece held_piece;
    init_piece_render(&held_piece, held_piece_shape);

    int x_offset, y_offset;
    if (held_piece_shape == I_PIECE) {
        x_offset = 41;
        y_offset = 49;
    } else if (held_piece_shape == O_PIECE) {
        x_offset = 45;
        y_offset = 52;
    } else {
        x_offset = 44;
        y_offset = 50;
    }

    render_piece(held_piece, x_offset, y_offset);
}

void render_next() {
    int x_offset, y_offset;
    y_offset = 43;

    for (int i = 0; i < 7; i++) {
        if (rand_bag[(rand_bag_loc + i) % 14] == INACTIVE) continue;

        Piece cur_piece;
        init_piece_render(&cur_piece, rand_bag[(rand_bag_loc + i) % 14]);

        
        if (cur_piece.shape == I_PIECE) {
            x_offset = 41;
            y_offset -= 6;
        } else if (cur_piece.shape == O_PIECE) {
            x_offset = 45;
            y_offset -= 4;
        } else {
            x_offset = 44;
            y_offset -= 6;
        }

        render_piece(cur_piece, x_offset, y_offset);

        if (cur_piece.shape == I_PIECE) y_offset += 2;
        else if (cur_piece.shape == O_PIECE) y_offset -= 2;
    }
}

//map char to font index (0-37)
//returns -2 for space, -1 for unknown
int char_to_idx(char c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'z') c = c - 'a' + 'A';
        if (c >= 'A' && c <= 'Z') return 10 + (c - 'A');
        if (c == ':') return 36;
        if (c == '!') return 37;
        if (c == '+') return 38;
        if (c == '<') return 39;
        if (c == '>') return 40;
        if (c == '?') return 41;
        if (c == '^') return 42;  //up arrow
        if (c == '_') return 43;  //down arrow
        if (c == '.') return 44;
        if (c == '-') return 45;
        if (c == ' ') return -2;
        return -1;
};

//compute total pixel width of text
int get_text_width(const char *s) {
    int total_w = 0;
    const char *p = s;

    while (*p) {
        int w = 0;
        int idx = char_to_idx(*p);

        if (idx >= 0) w = font_widths[idx];
        else if (idx == -2) w = SPACE_WIDTH; //space
        else w = 1; //unknown

        total_w += w;

        if (*(p + 1)) {
            if (!(*p == 'L' && *(p + 1) == 'T'))
                total_w += LETTER_SPACING;
        }

        p++;
    }

    return total_w;
}

//justify: -1=left, 0=center, 1=right
void draw_text(const char *s, int x, int y, int justify, bool underline, bool add_arrow, uint8_t shape_id) {
    
    int total_w = get_text_width(s);

    //determine bottom-left origin for drawing
    int origin_x = x;
    int origin_y = y;

    if (justify == 0) origin_x = x - (total_w / 2);
    else if (justify == 1) origin_x = x - total_w;

    char arrowed_text[64];
    if (add_arrow) {
        origin_x -= 4;
        snprintf(arrowed_text, sizeof(arrowed_text), ">%s", s);
        s = arrowed_text;
    }

    //draw each char left-to-right
    int cursor_x = origin_x;

    int start_of_underline = cursor_x;
    int end_of_underline = cursor_x;

    for (const char *p = s; *p; ++p) {
        int idx = char_to_idx(*p);
        int w = 0;

        //get width
        if (idx == -2) w = SPACE_WIDTH;
        else if (idx == -1) w = 1;

        else {
            w = font_widths[idx];
            
            //only draw pixels if it's a valid font character
            for (int row = 0; row < FONT_HEIGHT; ++row) {
                int fy = origin_y + row;
                if (fy < 0 || fy >= PANEL_HEIGHT) continue;

                for (int col = 0; col < w; ++col) {
                    if (!font_mask[idx][row][col]) continue;

                    int fx = cursor_x + col;
                    if (fx < 0 || fx >= PANEL_WIDTH) continue;

                    set_pixel_color(framebuffer[fy][fx], shape_id, false);

                    if (end_of_underline < fx) end_of_underline = fx;
                }
            }
        }

        //advance cursor
        cursor_x += w;

        //kerning
        if (*(p + 1)) {
            if ((*p == 'L' || *p == 'l') && (*(p + 1) == 'T' || *(p + 1) == 't')) {
               //if L next to T, don't add spacing
            } else {
               cursor_x += LETTER_SPACING;
            }
        }
    }

    if (underline && origin_y - 2 >= 0 && origin_y - 2 < PANEL_HEIGHT) {
        if (start_of_underline < 0) start_of_underline = 0;
        for (int x = start_of_underline; x <= end_of_underline && x < PANEL_WIDTH; x++) {
            set_pixel_color(framebuffer[origin_y-2][x], shape_id, false);
        }
    }
}

int show_fps = SHOW_FPS_DEF;

//right-aligned in the top right corner, `line` rows of text down, on a black backing exactly the
//size of the digits shown so they stay readable over the background. Capped at max_digits nines.
static void draw_counter(uint32_t value, int max_digits, int line, uint8_t color) {
    uint32_t cap = 1;
    for (int i = 0; i < max_digits; i++) cap *= 10;

    char text[12];
    snprintf(text, sizeof(text), "%lu", value >= cap ? cap - 1 : value);

    int y0 = FRAME_HEIGHT - FONT_HEIGHT - (FONT_HEIGHT + 1) * line;
    int text_w = get_text_width(text);
    for (int y = y0; y < y0 + FONT_HEIGHT; y++) {
        for (int x = FRAME_WIDTH - text_w; x < FRAME_WIDTH; x++) {
            memset(framebuffer[y][x], 0, 3);
        }
    }

    draw_text(text, FRAME_WIDTH, y0, 1, false, false, color);
}

static void render_fps() {
    static uint64_t window_start_us;
    static uint32_t frames, window_start_frames, window_start_refreshes, fps, refresh_hz;
    uint64_t now = time_us_64();
    uint32_t refreshes = display_refresh_count();

    frames++;
    if (now - window_start_us >= FPS_WINDOW_MS * 1000) {
        uint64_t elapsed = now - window_start_us;
        fps = (frames - window_start_frames) * 1000000ull / elapsed;
        refresh_hz = (refreshes - window_start_refreshes) * 1000000ull / elapsed;
        window_start_frames = frames;
        window_start_refreshes = refreshes;
        window_start_us = now;
    }

    if (show_fps == 1) {
        draw_counter(fps, 3, 0, SELECTED_TEXT);
    } else if (show_fps == 2) {
        draw_counter(refresh_hz, 4, 0, SELECTED_TEXT);
    } else if (show_fps == 3) {
        draw_counter(fps, 3, 0, L_PIECE);
        draw_counter(refresh_hz, 4, 1, SELECTED_TEXT);
    }
}

void wait_and_push_frame() {
    scores_tick();
    display_settings_tick();
    render_fps();
    display_present();
}

#define METER_X 7
#define METER_Y 17
#define METER_ROWS 40  //lines left: the goals divide this evenly

//the column left of the playfield: incoming garbage, or lines left
static void draw_meter_wall() {
    for (int y = METER_Y; y < FRAME_HEIGHT; y++) {
        for (int x = METER_X; x < METER_X + 3; x++) {
            if (y == METER_Y || x == METER_X)
                set_pixel_color(framebuffer[y][x], WALL, false);
        }
    }
}

void render_garbage_queue() {
    draw_meter_wall();

    //render dark red pieces
    int garbage_drawn = 0;
    int garbage_target = -garbage_queue;
    for (int y = METER_Y + 1; y < FRAME_WIDTH && garbage_drawn < garbage_target; y += 2) {
        set_block_color(y, METER_X + 1, OOB, false);
        garbage_drawn++;
    }
}

//1-pixel rows, each a share of the goal, gone once all its lines are cleared
static void render_lines_left(int left, int goal) {
    draw_meter_wall();
    if (left < 0) left = 0;

    const int rows = (left * METER_ROWS + goal - 1) / goal;
    for (int i = 0; i < rows; i++) {
        set_pixel_color(framebuffer[METER_Y + 1 + i][METER_X + 1], S_PIECE, false);
        set_pixel_color(framebuffer[METER_Y + 1 + i][METER_X + 2], S_PIECE, false);
    }
}

#define CAPTION_MS 1500
#define CAPTION_PERFECT_MS 3000  //the demo ends on it
#define CAPTION_LINES 2
#define CAPTION_X 21  //centered on the playfield; text up to 40 px wide stays clear of the next queue

static const char *caption[CAPTION_LINES];
static uint8_t caption_colors[CAPTION_LINES];
static int caption_count;
static uint32_t caption_ms, caption_for_ms;

static void caption_add(const char *text, uint8_t color) {
    if (caption_count < CAPTION_LINES) {
        caption[caption_count] = text;
        caption_colors[caption_count++] = color;
    }
}

void show_clear_caption(int lines, int tspin, bool b2b, int combo, bool perfect) {
    static const char *const names[] = {"", "SINGLE", "DOUBLE", "TRIPLE", "TETRIS"};
    static char combo_text[18];

    caption_count = 0;
    if (lines < 1 || lines > 4) return;
    //back-to-backs are shown by color alone
    const uint8_t name_color = b2b ? O_PIECE : lines == 4 ? I_PIECE : SELECTED_TEXT;

    if (perfect) {
        caption_add("PERFECT", S_PIECE);
        caption_add("CLEAR", S_PIECE);
    } else {
        if (tspin) caption_add("T-SPIN", b2b ? O_PIECE : T_PIECE);
        caption_add(names[lines], name_color);
        if (combo > 0) {
            snprintf(combo_text, sizeof(combo_text), "COMBO %d", combo);
            caption_add(combo_text, L_PIECE);
        }
    }
    caption_ms = to_ms_since_boot(get_absolute_time());
    caption_for_ms = perfect ? CAPTION_PERFECT_MS : CAPTION_MS;
}

static void render_caption() {
    if (!caption_count || to_ms_since_boot(get_absolute_time()) - caption_ms >= caption_for_ms) return;
    static const int ys[CAPTION_LINES][CAPTION_LINES] = {{7}, {10, 4}};  //the score and level rows
    for (int i = 0; i < caption_count; i++) {
        draw_text(caption[i], CAPTION_X, ys[caption_count - 1][i], 0, false, false, caption_colors[i]);
    }
}

void render_demo_title() {
    memcpy(framebuffer, title_background, sizeof(framebuffer));
    draw_text("PRESS", 32, 22, 0, false, false, SELECTED_TEXT);
    draw_text("ANY BUTTON", 32, 15, 0, false, false, SELECTED_TEXT);
    draw_text("TO START", 32, 8, 0, false, false, SELECTED_TEXT);
}

void dim_screen(float dim_factor) {
    if (dim_factor >= 1.0f) return;

    //8.8 fixed point: the build has no hardware FPU, so a float multiply per byte is very slow
    uint32_t scale = (uint32_t)(dim_factor * 256.0f + 0.5f);
    uint8_t *px = (uint8_t *)framebuffer;
    for (size_t i = 0; i < sizeof(framebuffer); i++) {
        px[i] = (px[i] * scale) >> 8;
    }
}

//dir: 0 = fadeout, 1 = fadein
void fade(int duration_ms, bool dir) {
    static uint8_t orig[sizeof(framebuffer)];
    memcpy(orig, framebuffer, sizeof(orig));

    uint32_t start = to_ms_since_boot(get_absolute_time());
    float progress;

    //time-based so the duration doesn't depend on the display's refresh rate
    do {
        uint32_t elapsed = to_ms_since_boot(get_absolute_time()) - start;
        progress = (elapsed >= (uint32_t)duration_ms) ? 1.0f : elapsed / (float)duration_ms;

        memcpy(framebuffer, orig, sizeof(orig));
        dim_screen(dir ? progress : 1.0f - progress);
        wait_and_push_frame();
    } while (progress < 1.0f);
}

void render_frame() {
    //render background
    memcpy(framebuffer, background, sizeof(framebuffer));

    //timed modes hide the board while paused, so a pause can't be used to plan
    const bool hidden = game_paused && mode_info[cur_mode].timed;

    if (!hidden) {
        render_matrix();

        //during generation active_piece only holds the shape about to spawn, not a real position
        if (cur_phase != GENERATION) {
            render_piece(ghost_piece, MATRIX_OFFSET_X, MATRIX_OFFSET_Y);
            render_piece(active_piece, MATRIX_OFFSET_X, MATRIX_OFFSET_Y);
        }

        render_hold();
        render_next();
    }

    char line1[32], line2[32];
    const uint32_t t = game_time_ms();
    snprintf(line1, sizeof(line1), "%06lu", score);
    snprintf(line2, sizeof(line2), "Level %02lu", level);

    if (cur_mode == MODE_BATTLE) {
        render_garbage_queue();
        snprintf(line2, sizeof(line2), "%02lu:%02lu", t / 60000, t / 1000 % 60);
    } else if (cur_mode == MODE_SPRINT || cur_mode == MODE_CHEESE) {
        const int goal = cur_lines;
        const int done = cur_mode == MODE_SPRINT ? total_lines_cleared : cheese_cleared;
        render_lines_left(goal - done, goal);
        format_time_ms(t, line1, sizeof(line1));
        const int left = done < goal ? goal - done : 0;
        snprintf(line2, sizeof(line2), left == 1 ? "%d line" : "%d lines", left);
    } else if (cur_mode == MODE_BLITZ) {
        const uint32_t secs_left = ((t < BLITZ_MS ? BLITZ_MS - t : 0) + 999) / 1000;
        snprintf(line2, sizeof(line2), "%lu:%02lu", secs_left / 60, secs_left % 60);
    } else if (cur_mode == MODE_SURVIVAL) {
        format_time_ms(t, line1, sizeof(line1));
        snprintf(line2, sizeof(line2), "%06lu", score);
    } else if (cur_mode == MODE_ZEN) {
        snprintf(line2, sizeof(line2), "%02lu:%02lu", t / 60000, t / 1000 % 60);
    }

    if (demo_mode) {
        render_caption();
    } else {
        draw_text(line1, 20, 10, 0, false, false, UNSELECTED_TEXT);
        draw_text(line2, 20, 4, 0, false, false, SELECTED_TEXT);
    }

    render_bursts(!hidden);

    if (game_paused) dim_screen(0.1f);
}

//3x the font size, over the playfield; 0 for none
void render_countdown(int n) {
    render_frame();
    if (n <= 0) return;

    const int idx = char_to_idx('0' + n);
    const int scale = 3;
    const int w = font_widths[idx] * scale;
    const int x0 = MATRIX_OFFSET_X + M_WIDTH - w / 2;
    const int y0 = MATRIX_OFFSET_Y + 20 - FONT_HEIGHT * scale / 2;

    for (int row = 0; row < FONT_HEIGHT * scale; row++) {
        for (int col = 0; col < w; col++) {
            if (font_mask[idx][row / scale][col / scale]) set_pixel_color(framebuffer[y0 + row][x0 + col], SELECTED_TEXT, false);
        }
    }
}

void render_main_menu(int cur_sel) {
    //logo
    memcpy(framebuffer, title_background, sizeof(framebuffer));

    draw_text("singleplayer", 32, 25, 0, false, cur_sel == 0, cur_sel == 0 ? SELECTED_TEXT : UNSELECTED_TEXT);
    draw_text("multiplayer", 32, 18, 0, false, cur_sel == 1, cur_sel == 1 ? SELECTED_TEXT : UNSELECTED_TEXT);

    draw_text("leaderboards", 32, 11, 0, false, cur_sel == 2, cur_sel == 2 ? SELECTED_TEXT : UNSELECTED_TEXT);
    draw_text("options", 32, 4, 0, false, cur_sel == 3, cur_sel == 3 ? SELECTED_TEXT : UNSELECTED_TEXT);
}

static void draw_hline(int y, int x0, int x1, uint8_t shape_id) {
    for (int x = x0; x <= x1; x++) set_pixel_color(framebuffer[y][x], shape_id, false);
}

#define SCORES_HEADER_Y 58
#define SCORES_TOP_Y 46     //first line of the first score shown
#define SCORES_BOTTOM_Y 5   //lowest line
#define SCORES_LINE 6
#define SCORES_GAP (SPACE_WIDTH + 2 * LETTER_SPACING)
#define SCORES_LEFT 2
#define SCORES_RIGHT 62

typedef struct {
    char rank[12], name[NAME_LEN + 1], score[16];
} score_texts_t;

static void score_texts(board_t board, int i, score_texts_t *t) {
    snprintf(t->rank, sizeof(t->rank), "%d", i + 1);
    name_text(high_scores[board][i].name, t->name);
    format_board_value(board, high_scores[board][i].score, t->score, sizeof(t->score));
}

static bool score_one_line(const score_texts_t *t) {
    const int w = get_text_width(t->rank) + get_text_width(t->name) + get_text_width(t->score) + 2 * SCORES_GAP;
    return w <= SCORES_RIGHT - SCORES_LEFT;
}

static int score_lines(board_t board, int i) {
    score_texts_t t;
    score_texts(board, i, &t);
    return score_one_line(&t) ? 1 : 2;
}

int high_scores_fit(board_t board, int top) {
    int y = SCORES_TOP_Y, n = 0;
    for (int i = top; i < num_high_scores[board]; i++) {
        const int lines = score_lines(board, i);
        if (y - (lines - 1) * SCORES_LINE < SCORES_BOTTOM_Y) break;
        y -= lines * SCORES_LINE + 2;
        n++;
    }
    return n;
}

//the board's name on top, with arrows toward its other line counts;
//place and name on the left, score on the right: on the same line if it fits, otherwise below.
//The selected score is all red.
void render_high_scores(board_t board, int top, int selected, bool prev, bool next) {
    display_clear();

    draw_text(board_info[board].name, 32, SCORES_HEADER_Y, 0, false, false, O_PIECE);
    if (prev) draw_text("<", 1, SCORES_HEADER_Y, -1, false, false, UNSELECTED_TEXT);
    if (next) draw_text(">", 63, SCORES_HEADER_Y, 1, false, false, UNSELECTED_TEXT);
    draw_hline(SCORES_HEADER_Y - 3, 0, FRAME_WIDTH - 1, GHOST);

    const int count = num_high_scores[board];
    if (!count) {
        draw_text("no scores yet", 32, 27, 0, false, false, UNSELECTED_TEXT);
        return;
    }

    const int shown = high_scores_fit(board, top);
    int y = SCORES_TOP_Y;
    for (int i = top; i < top + shown; i++) {
        score_texts_t t;
        score_texts(board, i, &t);
        const bool sel = i == selected;
        const uint8_t rank_color = sel ? Z_PIECE : I_PIECE;
        const uint8_t name_color = sel ? Z_PIECE : SELECTED_TEXT;
        const uint8_t score_color = sel ? Z_PIECE : UNSELECTED_TEXT;

        draw_text(t.rank, SCORES_LEFT, y, -1, false, false, rank_color);
        draw_text(t.name, SCORES_LEFT + get_text_width(t.rank) + SCORES_GAP, y, -1, false, false, name_color);
        if (!score_one_line(&t)) y -= SCORES_LINE;
        draw_text(t.score, SCORES_RIGHT, y, 1, false, false, score_color);

        if (i < top + shown - 1) draw_hline(y - 2, 0, FRAME_WIDTH - 1, GHOST);
        y -= SCORES_LINE + 2;
    }

    if (top > 0) draw_text("^", 32, SCORES_TOP_Y + 5, 0, false, false, UNSELECTED_TEXT);
    if (top + shown < count) draw_text("_", 32, 1, 0, false, false, UNSELECTED_TEXT);
}

#define SLOT_STEP 8   //5 px slots, 3 px apart

//letter slots centered on the screen, with arrows on the one being edited (-1 for none).
//seps: a character drawn in the gap after each slot (space for none), or NULL
static void draw_letter_slots(const char *chars, int count, int cursor, const char *seps) {
    const int x0 = 32 - (count * SLOT_STEP - 3) / 2;
    char text[2] = {0};

    for (int i = 0; i < count; i++) {
        const int x = x0 + i * SLOT_STEP;
        const bool editing = i == cursor;
        const uint8_t color = editing ? SELECTED_TEXT : UNSELECTED_TEXT;

        text[0] = chars[i];
        draw_text(text, x + 2, 34, 0, false, false, color);
        draw_hline(32, x, x + 4, editing ? SELECTED_TEXT : GHOST);

        if (seps && seps[i] != ' ') {
            text[0] = seps[i];
            draw_text(text, x + 6, 34, -1, false, false, UNSELECTED_TEXT);
        }

        if (editing) {
            draw_text("^", x + 2, 40, 0, false, false, color);
            draw_text("_", x + 2, 28, 0, false, false, color);
        }
    }
}

void render_name_entry(const char name[NAME_LEN], int cursor, int popup_sel, bool rude, const char *value) {
    display_clear();

    draw_text("enter name", 32, 56, 0, true, false, O_PIECE);
    draw_text(value, 32, 46, 0, false, false, UNSELECTED_TEXT);

    draw_letter_slots(name, NAME_LEN, popup_sel < 0 ? cursor : -1, NULL);

    if (popup_sel >= 0) {
        draw_text("save", 32, 14, 0, false, popup_sel == 0, popup_sel == 0 ? SELECTED_TEXT : UNSELECTED_TEXT);
        draw_text("cancel", 32, 7, 0, false, popup_sel == 1, popup_sel == 1 ? SELECTED_TEXT : UNSELECTED_TEXT);
    } else if (rude) {
        draw_text("how rude", 32, 12, 0, false, false, Z_PIECE);
    }
}

void render_name_reuse(const char *name, int cur_sel) {
    display_clear();

    draw_text("save as", 32, 38, 0, false, false, UNSELECTED_TEXT);
    draw_text(name, 32, 31, 0, false, false, S_PIECE);

    draw_text("yes", 32, 10, 0, false, cur_sel == 0, cur_sel == 0 ? SELECTED_TEXT : UNSELECTED_TEXT);
    draw_text("new name", 32, 3, 0, false, cur_sel == 1, cur_sel == 1 ? SELECTED_TEXT : UNSELECTED_TEXT);
}

void render_record_confirm(int cur_sel, bool quitting) {
    display_clear();

    draw_text("you got", 32, 52, 0, false, false, UNSELECTED_TEXT);
    draw_text("1st place!", 32, 45, 0, false, false, S_PIECE);

    draw_text(quitting ? "quit to title" : "play again", 32, 31, 0, false, false, I_PIECE);
    draw_text("anyway?", 32, 24, 0, false, false, I_PIECE);

    draw_text("yes", 32, 10, 0, false, cur_sel == 0, cur_sel == 0 ? SELECTED_TEXT : UNSELECTED_TEXT);
    draw_text("no", 32, 3, 0, false, cur_sel == 1, cur_sel == 1 ? SELECTED_TEXT : UNSELECTED_TEXT);
}

void render_code_entry(const char *title, const char *code, int len, int cursor, const char *seps) {
    display_clear();
    draw_text(title, 32, 52, 0, true, false, O_PIECE);
    draw_letter_slots(code, len, cursor, seps);
}

void render_admin_menu(int cur_sel) {
    static const char *const items[] = {"reset scores", "remove score", "add score", "back"};

    display_clear();
    draw_text("admin", 32, 52, 0, true, false, O_PIECE);
    for (int i = 0; i < 4; i++) {
        draw_text(items[i], 32, 31 - 8 * i, 0, false, cur_sel == i, cur_sel == i ? SELECTED_TEXT : UNSELECTED_TEXT);
    }
}

static void draw_description(char desc[2][24]) {
    draw_text(desc[0], 32, 57, 0, false, false, UNSELECTED_TEXT);
    draw_text(desc[1], 32, 50, 0, false, false, UNSELECTED_TEXT);
    draw_hline(46, 0, FRAME_WIDTH - 1, GHOST);
}

#define MODE_ROWS 6         //below the description, without arrows
#define MODE_SCROLL_ROWS 5  //with them

void render_mode_select(char desc[2][24], const char *const names[], int count, int cur_sel) {
    display_clear();
    draw_description(desc);

    //when it all fits: the last item (back) at the bottom, the modes centered above it. Else scrolled
    //between the arrows
    int first = 0, rows = count, top_y;
    if (count <= MODE_ROWS) {
        const int modes = count - 1;
        top_y = 8 + (38 - (7 * modes - 2)) / 2 + 7 * (modes - 1);
        draw_text(names[modes], 32, 3, 0, false, cur_sel == modes, cur_sel == modes ? SELECTED_TEXT : UNSELECTED_TEXT);
        rows = modes;
    } else {
        rows = MODE_SCROLL_ROWS;
        first = cur_sel - rows + 1;
        if (first < 0) first = 0;
        top_y = 35;
        if (first > 0) draw_text("^", 32, 42, 0, false, false, UNSELECTED_TEXT);
        if (first + rows < count) draw_text("_", 32, 2, 0, false, false, UNSELECTED_TEXT);
    }

    for (int i = first; i < count && i < first + rows; i++) {
        draw_text(names[i], 32, top_y - 7 * (i - first), 0, false, cur_sel == i, cur_sel == i ? SELECTED_TEXT : UNSELECTED_TEXT);
    }
}

static void draw_option(const char *label, const char *value, int y, bool selected);

void render_mode_options(char desc[2][24], const char *const labels[], const char *const values[], int num_opts, int cur_sel) {
    display_clear();
    draw_description(desc);
    //a label with a line break takes two rows, the value on the second
    int y = 38;
    for (int i = 0; i < num_opts; i++) {
        const char *br = strchr(labels[i], '\n');
        if (br) {
            char first[24];
            snprintf(first, sizeof(first), "%.*s", (int)(br - labels[i]), labels[i]);
            draw_text(first, 2, y, -1, false, false, I_PIECE);
            y -= 7;
        }
        draw_option(br ? br + 1 : labels[i], values[i], y, cur_sel == i);
        y -= 7;
    }
    draw_text("start", 32, 10, 0, false, cur_sel == num_opts, cur_sel == num_opts ? SELECTED_TEXT : UNSELECTED_TEXT);
    draw_text("back", 32, 3, 0, false, cur_sel == num_opts + 1, cur_sel == num_opts + 1 ? SELECTED_TEXT : UNSELECTED_TEXT);
}

#define LIST_ROWS 7

void render_list(const char *title, const char *const items[], int count, int cur_sel) {
    display_clear();
    draw_text(title, 32, 56, 0, true, false, O_PIECE);

    //a scrolling list gives up its last row to the down arrow
    const int rows = count > LIST_ROWS ? LIST_ROWS - 1 : LIST_ROWS;
    int first = cur_sel - rows + 1;
    if (first < 0) first = 0;
    for (int i = first; i < count && i < first + rows; i++) {
        draw_text(items[i], 32, 42 - 7 * (i - first), 0, false, cur_sel == i, cur_sel == i ? SELECTED_TEXT : UNSELECTED_TEXT);
    }

    if (first > 0) draw_text("^", 32, 49, 0, false, false, UNSELECTED_TEXT);
    if (first + rows < count) draw_text("_", 32, 2, 0, false, false, UNSELECTED_TEXT);
}

void render_lobby_wait(const char *line1, const char *line2) {
    display_clear();
    draw_text("waiting", 32, 52, 0, true, false, O_PIECE);
    draw_text(line1, 32, 34, 0, false, false, UNSELECTED_TEXT);
    draw_text(line2, 32, 27, 0, false, false, UNSELECTED_TEXT);
    draw_text("back", 32, 3, 0, false, true, SELECTED_TEXT);
}

static void draw_option(const char *label, const char *value, int y, bool selected);

//0 - sleep, 1 - demo, 2 - restart, 3 - idle, 4 - demo length, 5 - cancel
void render_power_menu(int cur_sel, bool idle_demo, const char *demo_length) {
    static const char *const actions[] = {"sleep", "demo", "restart"};

    display_clear();
    draw_text("power", 32, 52, 0, true, false, O_PIECE);
    for (int i = 0; i < 3; i++) {
        draw_text(actions[i], 32, 42 - 7 * i, 0, false, cur_sel == i, cur_sel == i ? SELECTED_TEXT : UNSELECTED_TEXT);
    }
    draw_option("idle:", idle_demo ? "demo" : "sleep", 18, cur_sel == 3);
    draw_option("demo:", demo_length, 11, cur_sel == 4);
    draw_text("cancel", 32, 2, 0, false, cur_sel == 5, cur_sel == 5 ? SELECTED_TEXT : UNSELECTED_TEXT);
}

void render_admin_confirm(const char *line1, const char *line2, bool line1_red, int cur_sel) {
    display_clear();
    draw_text(line1, 32, 45, 0, false, false, line1_red ? Z_PIECE : UNSELECTED_TEXT);
    draw_text(line2, 32, 38, 0, false, false, Z_PIECE);
    draw_text("yes", 32, 10, 0, false, cur_sel == 0, cur_sel == 0 ? SELECTED_TEXT : UNSELECTED_TEXT);
    draw_text("cancel", 32, 3, 0, false, cur_sel == 1, cur_sel == 1 ? SELECTED_TEXT : UNSELECTED_TEXT);
}

static void draw_option(const char *label, const char *value, int y, bool selected) {
    char text[40];
    draw_text(label, 2, y, -1, false, false, I_PIECE);
    if (selected) snprintf(text, sizeof(text), "<%s>", value);
    else snprintf(text, sizeof(text), "%s", value);
    draw_text(text, 62, y, 1, false, false, selected ? SELECTED_TEXT : UNSELECTED_TEXT);
}

void render_options_menu(int cur_sel) {
    //0 - game
    //1 - audio
    //2 - display
    //3 - back

    display_clear();

    draw_text("options", 32, 56, 0, true, false, O_PIECE);

    draw_text("game", 32, 40, 0, false, cur_sel == 0, cur_sel == 0 ? SELECTED_TEXT : UNSELECTED_TEXT);
    draw_text("audio", 32, 32, 0, false, cur_sel == 1, cur_sel == 1 ? SELECTED_TEXT : UNSELECTED_TEXT);
    draw_text("display", 32, 24, 0, false, cur_sel == 2, cur_sel == 2 ? SELECTED_TEXT : UNSELECTED_TEXT);
    draw_text("back", 32, 9, 0, false, cur_sel == 3, cur_sel == 3 ? SELECTED_TEXT : UNSELECTED_TEXT);
}

void render_game_options(int cur_sel) {
    //0 - hard drop dir
    //1 - line clear effect
    //2 - fps counter
    //3 - back
    //4 - reset
    static const char *const fps_names[SHOW_FPS_MODES] = {"off", "game", "panel", "both"};

    display_clear();

    draw_text("game", 32, 56, 0, true, false, O_PIECE);

    draw_option("hard drop:", hard_drop_dir ? "up" : "dwn", 46, cur_sel == 0);
    draw_option("effects:", clear_effect ? "on" : "off", 39, cur_sel == 1);
    draw_option("fps:", fps_names[show_fps], 32, cur_sel == 2);

    draw_text("back", 32, 9, 0, false, cur_sel == 3, cur_sel == 3 ? SELECTED_TEXT : UNSELECTED_TEXT);
    draw_text("reset", 32, 2, 0, false, cur_sel == 4, cur_sel == 4 ? SELECTED_TEXT : UNSELECTED_TEXT);
}

static void volume_text(char *text, size_t size, int volume) {
    if (volume) snprintf(text, size, "%d", volume);
    else snprintf(text, size, "off");
}

void render_audio_options(int cur_sel) {
    //0 - music (song choice)
    //1 - music volume
    //2 - sfx volume
    //3 - back
    //4 - reset

    char text[32];

    display_clear();

    draw_text("audio", 32, 56, 0, true, false, O_PIECE);

    switch (song_choice) {
        case THEMEA_SONG: strcpy(text, "song a"); break;
        case THEMEB_SONG: strcpy(text, "song B"); break;
        case THEMEC_SONG: strcpy(text, "song C"); break;
        case THEMED_SONG: strcpy(text, "song D"); break;
        default: strcpy(text, "off"); break;
    }
    draw_option("music:", text, 46, cur_sel == 0);

    volume_text(text, sizeof(text), song_volume);
    draw_option("music vol:", text, 39, cur_sel == 1);

    volume_text(text, sizeof(text), sfx_volume);
    draw_option("sfx vol:", text, 32, cur_sel == 2);

    draw_text("back", 32, 9, 0, false, cur_sel == 3, cur_sel == 3 ? SELECTED_TEXT : UNSELECTED_TEXT);
    draw_text("reset", 32, 2, 0, false, cur_sel == 4, cur_sel == 4 ? SELECTED_TEXT : UNSELECTED_TEXT);
}

//draws a piece in its spawn rotation with its lowest, leftmost block at (x, y), clipped to the
//panel; returns its width in px
static int draw_piece_at(int shape, int x, int y) {
    const int size = (shape == I_PIECE) ? 5 : (shape == O_PIECE) ? 2 : 3;
    const uint8_t *mask = piece_masks[shape];

    int min_x = size, max_x = 0, min_y = size;
    for (int my = 0; my < size; my++) {
        for (int mx = 0; mx < size; mx++) {
            if (!mask[my * size + mx]) continue;
            if (mx < min_x) min_x = mx;
            if (mx > max_x) max_x = mx;
            if (my < min_y) min_y = my;
        }
    }

    for (int my = 0; my < size; my++) {
        for (int mx = 0; mx < size; mx++) {
            if (!mask[my * size + mx]) continue;
            for (int p = 0; p < 4; p++) {
                int fx = x + (mx - min_x) * 2 + (p & 1);
                int fy = y + (my - min_y) * 2 + (p >> 1);
                if (fx < 0 || fx >= FRAME_WIDTH || fy < 0 || fy >= FRAME_HEIGHT) continue;
                set_pixel_color(framebuffer[fy][fx], shape, false);
            }
        }
    }

    return (max_x - min_x + 1) * 2;
}

//all seven pieces side by side, 64 px per repeat, scrolling right `offset` px and wrapping
static void draw_piece_row(int y, int offset) {
    for (int copy = -FRAME_WIDTH; copy <= 0; copy += FRAME_WIDTH) {
        int x = offset + copy;
        for (int shape = 0; shape < 7; shape++) {
            x += draw_piece_at(shape, x, y) + 3;
        }
    }
}

//brightness_pct: percent of the default. bits: planes per color. speed: px/s of the fastest test row.
void render_display_options(int cur_sel, int brightness_pct, uint32_t refresh_hz, int bits, int speed) {
    //0 - brightness
    //1 - refresh rate
    //2 - bit depth
    //3 - back
    //4 - reset

    char text[32];
    char text2[40];

    display_clear();

    draw_text("display", 32, 56, 0, true, false, O_PIECE);

    draw_text("bright:", 2, 47, -1, false, false, I_PIECE);
    snprintf(text, sizeof(text), "%d", brightness_pct);
    if (cur_sel == 0) snprintf(text2, sizeof(text2), "<%s>", text);
    else strcpy(text2, text);
    draw_text(text2, 62, 47, 1, false, false, cur_sel == 0 ? SELECTED_TEXT : UNSELECTED_TEXT);

    draw_text("refresh:", 2, 41, -1, false, false, I_PIECE);
    snprintf(text, sizeof(text), "%lu", refresh_hz);
    if (cur_sel == 1) snprintf(text2, sizeof(text2), "<%s>", text);
    else strcpy(text2, text);
    draw_text(text2, 62, 41, 1, false, false, cur_sel == 1 ? SELECTED_TEXT : UNSELECTED_TEXT);

    draw_text("bit depth:", 2, 35, -1, false, false, I_PIECE);
    snprintf(text, sizeof(text), "%d", bits);
    if (cur_sel == 2) snprintf(text2, sizeof(text2), "<%s>", text);
    else strcpy(text2, text);
    draw_text(text2, 62, 35, 1, false, false, cur_sel == 2 ? SELECTED_TEXT : UNSELECTED_TEXT);

    //test speed in px/s, replaced by bit depth
    // draw_text("speed:", 2, 35, -1, false, false, I_PIECE);
    // snprintf(text, sizeof(text), "%d", speed);
    // if (cur_sel == 2) snprintf(text2, sizeof(text2), "<%s>", text);
    // else strcpy(text2, text);
    // draw_text(text2, 62, 35, 1, false, false, cur_sel == 2 ? SELECTED_TEXT : UNSELECTED_TEXT);

    //minimum pulse in ns, replaced by the test speed
    // draw_text("pulse:", 2, 35, -1, false, false, I_PIECE);
    // snprintf(text, sizeof(text), "%lu", pulse_ns);
    // if (cur_sel == 2) snprintf(text2, sizeof(text2), "<%s>", text);
    // else strcpy(text2, text);
    // draw_text(text2, 62, 35, 1, false, false, cur_sel == 2 ? SELECTED_TEXT : UNSELECTED_TEXT);

    //grey ramp, black to white: with gamma it should brighten evenly. If the left end's steps merge,
    //go black or jump, the minimum pulse is shorter than the panel can show (most visible at low brightness)
    for (int y = 31; y <= 32; y++) {
        for (int x = 0; x < FRAME_WIDTH; x++) memset(framebuffer[y][x], x * 255 / (FRAME_WIDTH - 1), 3);
    }

    //motion test: rows at 1/8, 1/3 and all of `speed`, independent of refresh and frame rate.
    //Slower rates move the same speed in bigger, less frequent steps.
    const uint64_t t = time_us_64();
    static const int divisors[3] = {8, 3, 1};
    for (int i = 0; i < 3; i++) {
        int offset = (int)(t * (uint64_t)speed / (divisors[i] * 1000000ull) % FRAME_WIDTH);
        draw_piece_row(26 - 6 * i, offset);
    }

    draw_text("back", 32, 8, 0, false, cur_sel == 3, cur_sel == 3 ? SELECTED_TEXT : UNSELECTED_TEXT);
    draw_text("reset", 32, 2, 0, false, cur_sel == 4, cur_sel == 4 ? SELECTED_TEXT : UNSELECTED_TEXT);
}

static const char *ordinal_suffix(int n) {
    if (n % 100 >= 11 && n % 100 <= 13) return "th";
    switch (n % 10) {
        case 1: return "st";
        case 2: return "nd";
        case 3: return "rd";
        default: return "th";
    }
}

//place: 0-based place in the high scores, -1 if none. With one, the place and a save option take two
//more rows, so everything is packed closer.
void render_game_over(int cur_sel, bool mp_wait, bool game_was_mp, int place, bool saved) {
    char text[32];

    display_clear();

    int col = Z_PIECE;
    if (game_was_mp && game_over == 4) {
        col = O_PIECE;
        strcpy(text, "you tied!");
    } else if (game_was_mp && game_over == -1) {
        col = S_PIECE;
        strcpy(text, "you win!");
    } else if (game_was_mp) {
        strcpy(text, "you lose!");
    } else if (place == 0) {
        col = S_PIECE;
        strcpy(text, "new record");
    } else if (game_over == -1) {
        col = S_PIECE;
        strcpy(text, cur_mode == MODE_BLITZ ? "time up!" : "finished!");
    } else {
        strcpy(text, "game over");
    }

    draw_text(text, 32, 56, 0, true, false, col);

    const bool has_place = place >= 0;
    if (has_place) {
        snprintf(text, sizeof(text), "%d%s place", place + 1, ordinal_suffix(place + 1));
        draw_text(text, 32, 47, 0, false, false, O_PIECE);
    }

    const int stat_y = has_place ? 40 : 41;
    const int stat_step = has_place ? 6 : 7;

    //label, value: four rows
    char labels[4][16], values[4][16];
    const bool timed = cur_mode == MODE_SPRINT || cur_mode == MODE_CHEESE || cur_mode == MODE_SURVIVAL;

    strcpy(labels[0], "score:");
    snprintf(values[0], sizeof(values[0]), "%06lu", score);
    strcpy(labels[1], "time:");
    if (timed) format_time_ms(final_time_ms, values[1], sizeof(values[1]));
    else snprintf(values[1], sizeof(values[1]), "%02lu:%02lu", final_time_ms / 60000, final_time_ms / 1000 % 60);

    if (cur_mode == MODE_BATTLE) {
        strcpy(labels[2], "lines sent:");
        snprintf(values[2], sizeof(values[2]), "%02d", total_lines_sent);
        strcpy(labels[3], "lines rcvd:");
        snprintf(values[3], sizeof(values[3]), "%02d", total_lines_rcvd);
    } else {
        strcpy(labels[2], cur_mode == MODE_CHEESE ? "rows:" : "lines:");
        snprintf(values[2], sizeof(values[2]), "%02d", cur_mode == MODE_CHEESE ? cheese_cleared : total_lines_cleared);
        strcpy(labels[3], mode_levels_up(cur_mode) ? "level:" : "gravity:");
        snprintf(values[3], sizeof(values[3]), "%02lu", level);
    }

    //the time first where it's what counts
    const int order[4] = {timed ? 1 : 0, timed ? 0 : 1, 2, 3};
    for (int i = 0; i < 4; i++) {
        const int y = stat_y - i * stat_step;
        draw_text(labels[order[i]], 5, y, -1, false, false, I_PIECE);
        draw_text(values[order[i]], 59, y, 1, false, false, UNSELECTED_TEXT);
    }

    if (game_was_mp) {
        if (!mp_wait) draw_text("rematch", 32, 10, 0, false, cur_sel == 0, cur_sel == 0 ? SELECTED_TEXT : UNSELECTED_TEXT);
        else draw_text("rematch", 32, 10, 0, false, true, S_PIECE);
        draw_text("quit to title", 32, 3, 0, false, cur_sel == 1, cur_sel == 1 ? SELECTED_TEXT : UNSELECTED_TEXT);
    } else if (has_place) {
        draw_text("play again", 32, 15, 0, false, cur_sel == 0, cur_sel == 0 ? SELECTED_TEXT : UNSELECTED_TEXT);
        if (saved) draw_text("score saved", 32, 9, 0, false, false, S_PIECE);
        else draw_text("save score", 32, 9, 0, false, cur_sel == 1, cur_sel == 1 ? SELECTED_TEXT : UNSELECTED_TEXT);
        draw_text("quit to title", 32, 3, 0, false, cur_sel == 2, cur_sel == 2 ? SELECTED_TEXT : UNSELECTED_TEXT);
    } else {
        draw_text("play again", 32, 10, 0, false, cur_sel == 0, cur_sel == 0 ? SELECTED_TEXT : UNSELECTED_TEXT);
        draw_text("quit to title", 32, 3, 0, false, cur_sel == 1, cur_sel == 1 ? SELECTED_TEXT : UNSELECTED_TEXT);
    }
}

void render_pause(int cur_sel, bool can_restart) {
    static const char *const items[] = {"resume", "restart", "quit game"};

    draw_text("paused", 32, 50, 0, true, false, S_PIECE);
    for (int i = 0, row = 0; i < 3; i++) {
        if (i == 1 && !can_restart) continue;
        draw_text(items[i], 32, 30 - 8 * row, 0, false, cur_sel == row, cur_sel == row ? SELECTED_TEXT : UNSELECTED_TEXT);
        row++;
    }
}

void render_disconnected() {
    draw_text("disconnected", 32, 50, 0, true, false, Z_PIECE);
    draw_text("press up+b", 32, 30, 0, false, false, UNSELECTED_TEXT);
    draw_text("to quit", 32, 24, 0, false, false, UNSELECTED_TEXT);
}