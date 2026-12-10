#include "pico/stdlib.h"
#include <stdio.h>
#include <string.h>
#include "graphics.h"
#include "sound.h"
#include "tetris.h"
#include "display.h"
#include "assets.h"
#include "input.h"
#include "scores.h"
#include "main.h"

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

#if SHOW_FPS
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

#if SHOW_FPS == 1
    draw_counter(fps, 3, 0, SELECTED_TEXT);
#elif SHOW_FPS == 2
    draw_counter(refresh_hz, 4, 0, SELECTED_TEXT);
#else
    draw_counter(fps, 3, 0, L_PIECE);
    draw_counter(refresh_hz, 4, 1, SELECTED_TEXT);
#endif
}
#endif

void wait_and_push_frame() {
    scores_tick();
    display_settings_tick();
#if SHOW_FPS
    render_fps();
#endif
    display_present();
}

void render_garbage_queue() {
    //render extra wall
    int y_offset = 17;
    int x_offset = 7;
    for (int y = y_offset; y < FRAME_HEIGHT; y++) {
        for (int x = x_offset; x < x_offset + 3; x++) {
            if (y == y_offset || x == x_offset)
                set_pixel_color(framebuffer[y][x], WALL, false);
        }
    }

    //render dark red pieces
    int garbage_drawn = 0;
    int garbage_target = -garbage_queue;
    for (int y = y_offset + 1; y < FRAME_WIDTH && garbage_drawn < garbage_target; y += 2) {
        set_block_color(y, x_offset + 1, OOB, false);
        garbage_drawn++;
    }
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

    render_matrix();

    //during generation active_piece only holds the shape about to spawn, not a real position
    if (cur_phase != GENERATION) {
        render_piece(ghost_piece, MATRIX_OFFSET_X, MATRIX_OFFSET_Y);
        render_piece(active_piece, MATRIX_OFFSET_X, MATRIX_OFFSET_Y);
    }

    render_hold();
    render_next();

    if (multiplayer) render_garbage_queue();

    char text[32];

    //render score
    snprintf(text, sizeof(text), "%06lu", score);
    draw_text(text, 20, 10, 0, false, false, UNSELECTED_TEXT);

    if (multiplayer) {
    //render time
        uint32_t cur_time;
        if (!game_paused) cur_time = (to_ms_since_boot(get_absolute_time()) - game_start_time) / 1000;
        else cur_time = (game_paused_time - game_start_time) / 1000;
        snprintf(text, sizeof(text), "%02lu:%02lu", cur_time/60, cur_time%60);
        draw_text(text, 20, 4, 0, false, false, SELECTED_TEXT);
    } else {
        snprintf(text, sizeof(text), "Level %02lu", level);
        draw_text(text, 20, 4, 0, false, false, SELECTED_TEXT);
    }

    if (game_paused) dim_screen(0.1f);
}

void render_main_menu(int cur_sel, bool mp_wait) {
    //logo
    memcpy(framebuffer, title_background, sizeof(framebuffer));

    draw_text("singleplayer", 32, 25, 0, false, cur_sel == 0, cur_sel == 0 ? SELECTED_TEXT : UNSELECTED_TEXT);

    if (!mp_wait) draw_text("multiplayer", 32, 18, 0, false, cur_sel == 1, cur_sel == 1 ? SELECTED_TEXT : UNSELECTED_TEXT);
    else draw_text("multiplayer", 32, 18, 0, false, true, S_PIECE);

    draw_text("high scores", 32, 11, 0, false, cur_sel == 2, cur_sel == 2 ? SELECTED_TEXT : UNSELECTED_TEXT);
    draw_text("options", 32, 4, 0, false, cur_sel == 3, cur_sel == 3 ? SELECTED_TEXT : UNSELECTED_TEXT);
}

static void draw_hline(int y, int x0, int x1, uint8_t shape_id) {
    for (int x = x0; x <= x1; x++) set_pixel_color(framebuffer[y][x], shape_id, false);
}

#define SCORES_TOP_Y 53     //first line of the first score shown
#define SCORES_BOTTOM_Y 5   //lowest line
#define SCORES_LINE 6
#define SCORES_GAP (SPACE_WIDTH + 2 * LETTER_SPACING)
#define SCORES_LEFT 2
#define SCORES_RIGHT 62

typedef struct {
    char rank[12], name[NAME_LEN + 1], score[12];
} score_texts_t;

static void score_texts(int i, score_texts_t *t) {
    snprintf(t->rank, sizeof(t->rank), "%d", i + 1);
    name_text(high_scores[i].name, t->name);
    snprintf(t->score, sizeof(t->score), "%06lu", high_scores[i].score);
}

static bool score_one_line(const score_texts_t *t) {
    const int w = get_text_width(t->rank) + get_text_width(t->name) + get_text_width(t->score) + 2 * SCORES_GAP;
    return w <= SCORES_RIGHT - SCORES_LEFT;
}

static int score_lines(int i) {
    score_texts_t t;
    score_texts(i, &t);
    return score_one_line(&t) ? 1 : 2;
}

int high_scores_fit(int top) {
    int y = SCORES_TOP_Y, n = 0;
    for (int i = top; i < num_high_scores; i++) {
        const int lines = score_lines(i);
        if (y - (lines - 1) * SCORES_LINE < SCORES_BOTTOM_Y) break;
        y -= lines * SCORES_LINE + 2;
        n++;
    }
    return n;
}

//place and name on the left, score on the right: on the same line if it fits, otherwise below
//The selected score is all red.
void render_high_scores(int top, int selected) {
    display_clear();

    if (!num_high_scores) {
        draw_text("no scores yet", 32, 30, 0, false, false, UNSELECTED_TEXT);
        return;
    }

    const int shown = high_scores_fit(top);
    int y = SCORES_TOP_Y;
    for (int i = top; i < top + shown; i++) {
        score_texts_t t;
        score_texts(i, &t);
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

    if (top > 0) draw_text("^", 32, 59, 0, false, false, UNSELECTED_TEXT);
    if (top + shown < num_high_scores) draw_text("_", 32, 1, 0, false, false, UNSELECTED_TEXT);
}

#define SLOT_STEP 8   //5 px slots, 3 px apart

//letter slots centered on the screen, with arrows on the one being edited (-1 for none)
static void draw_letter_slots(const char *chars, int count, int cursor) {
    const int x0 = 32 - (count * SLOT_STEP - 3) / 2;
    char text[2] = {0};

    for (int i = 0; i < count; i++) {
        const int x = x0 + i * SLOT_STEP;
        const bool editing = i == cursor;
        const uint8_t color = editing ? SELECTED_TEXT : UNSELECTED_TEXT;

        text[0] = chars[i];
        draw_text(text, x + 2, 34, 0, false, false, color);
        draw_hline(32, x, x + 4, editing ? SELECTED_TEXT : GHOST);

        if (editing) {
            draw_text("^", x + 2, 40, 0, false, false, color);
            draw_text("_", x + 2, 28, 0, false, false, color);
        }
    }
}

void render_name_entry(const char name[NAME_LEN], int cursor, int popup_sel, bool rude, uint32_t new_score) {
    char text[16];

    display_clear();

    draw_text("enter name", 32, 56, 0, true, false, O_PIECE);
    snprintf(text, sizeof(text), "%06lu", new_score);
    draw_text(text, 32, 46, 0, false, false, UNSELECTED_TEXT);

    draw_letter_slots(name, NAME_LEN, popup_sel < 0 ? cursor : -1);

    if (popup_sel >= 0) {
        draw_text("save", 32, 14, 0, false, popup_sel == 0, popup_sel == 0 ? SELECTED_TEXT : UNSELECTED_TEXT);
        draw_text("cancel", 32, 7, 0, false, popup_sel == 1, popup_sel == 1 ? SELECTED_TEXT : UNSELECTED_TEXT);
    } else if (rude) {
        draw_text("how rude", 32, 12, 0, false, false, Z_PIECE);
    }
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

void render_code_entry(const char *title, const char *code, int len, int cursor) {
    display_clear();
    draw_text(title, 32, 52, 0, true, false, O_PIECE);
    draw_letter_slots(code, len, cursor);
}

void render_admin_menu(int cur_sel) {
    static const char *const items[] = {"reset scores", "remove score", "add score", "back"};

    display_clear();
    draw_text("admin", 32, 52, 0, true, false, O_PIECE);
    for (int i = 0; i < 4; i++) {
        draw_text(items[i], 32, 31 - 8 * i, 0, false, cur_sel == i, cur_sel == i ? SELECTED_TEXT : UNSELECTED_TEXT);
    }
}

void render_power_menu(int cur_sel) {
    static const char *const items[] = {"sleep", "restart", "cancel"};

    display_clear();
    draw_text("power", 32, 52, 0, true, false, O_PIECE);
    for (int i = 0; i < 3; i++) {
        draw_text(items[i], 32, 31 - 8 * i, 0, false, cur_sel == i, cur_sel == i ? SELECTED_TEXT : UNSELECTED_TEXT);
    }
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
    //1 - starting level
    //2 - goal (variable vs fixed)
    //3 - mp gravity time
    //4 - back
    //5 - reset

    char text[32];

    display_clear();

    draw_text("game", 32, 56, 0, true, false, O_PIECE);

    draw_option("hard drop:", hard_drop_dir ? "up" : "dwn", 46, cur_sel == 0);

    snprintf(text, sizeof(text), "%02d", start_level);
    draw_option("start level:", text, 39, cur_sel == 1);

    draw_option("goal:", fixed_level_system ? "fixed" : "variable", 32, cur_sel == 2);

    if (mp_level_timer > 0 && mp_level_timer < 41) snprintf(text, sizeof(text), "%02d", mp_level_timer);
    else strcpy(text, "off");
    draw_option("grav time:", text, 25, cur_sel == 3);

    draw_text("back", 32, 9, 0, false, cur_sel == 4, cur_sel == 4 ? SELECTED_TEXT : UNSELECTED_TEXT);
    draw_text("reset", 32, 2, 0, false, cur_sel == 5, cur_sel == 5 ? SELECTED_TEXT : UNSELECTED_TEXT);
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
    if (game_was_mp && game_over == -1) {
        col = S_PIECE;
        strcpy(text, "you win!");
    } else if (game_was_mp) {
        strcpy(text, "you lose!");
    } else if (place == 0) {
        col = S_PIECE;
        strcpy(text, "new record");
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

    draw_text("score:", 5, stat_y, -1, false, false, I_PIECE);
    snprintf(text, sizeof(text), "%06lu", score);
    draw_text(text, 59, stat_y, 1, false, false, UNSELECTED_TEXT);

    draw_text("time:", 5, stat_y - stat_step, -1, false, false, I_PIECE);
    snprintf(text, sizeof(text), "%02d:%02d", final_time/60, final_time%60);
    draw_text(text, 59, stat_y - stat_step, 1, false, false, UNSELECTED_TEXT);

    if (game_was_mp) {
        draw_text("lines sent:", 5, 27, -1, false, false, I_PIECE);
        snprintf(text, sizeof(text), "%02d", total_lines_sent);
        draw_text(text, 59, 27, 1, false, false, UNSELECTED_TEXT);

        draw_text("lines rcvd:", 5, 20, -1, false, false, I_PIECE);
        snprintf(text, sizeof(text), "%02d", total_lines_rcvd);
        draw_text(text, 59, 20, 1, false, false, UNSELECTED_TEXT);
    } else {
        draw_text("lines:", 5, stat_y - 2 * stat_step, -1, false, false, I_PIECE);
        snprintf(text, sizeof(text), "%02d", total_lines_cleared);
        draw_text(text, 59, stat_y - 2 * stat_step, 1, false, false, UNSELECTED_TEXT);

        draw_text("level:", 5, stat_y - 3 * stat_step, -1, false, false, I_PIECE);
        snprintf(text, sizeof(text), "%02lu", level);
        draw_text(text, 59, stat_y - 3 * stat_step, 1, false, false, UNSELECTED_TEXT);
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

void render_pause(int cur_sel) {
    draw_text("paused", 32, 50, 0, true, false, S_PIECE);
    draw_text("resume", 32, 30, 0, false, cur_sel == 0, cur_sel == 0 ? SELECTED_TEXT : UNSELECTED_TEXT);
    draw_text("quit game", 32, 22, 0, false, cur_sel == 1, cur_sel == 1 ? SELECTED_TEXT : UNSELECTED_TEXT);
}

void render_disconnected() {
    draw_text("disconnected", 32, 50, 0, true, false, Z_PIECE);
    draw_text("press up+b", 32, 30, 0, false, false, UNSELECTED_TEXT);
    draw_text("to quit", 32, 24, 0, false, false, UNSELECTED_TEXT);
}