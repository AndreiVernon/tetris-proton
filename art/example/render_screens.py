"""Faithful Python port of src/graphics.c rendering, used to produce README screenshots.

Assets (background, title_background, font) are parsed straight out of include/assets.h.
"""
import os
import re
import sys
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "..", "..")
OUT_DIR = sys.argv[2] if len(sys.argv) > 2 else HERE
SCALE = 8

src = open(f"{REPO}/include/assets.h", encoding="utf-8").read()

# ---- colors (assets.h, V = 1) ----
# assets.h values are tuned for the LED panel; render with the on-screen design palette
# that art/asset_generator.py maps to each macro (same as the mockups).
# some colors are edited to match the look on the target LCD panel
COL = {
    "FULL_WHITE": (255, 255, 255), "WARM_WHITE": (249, 255, 178), "BLACK": (0, 0, 0),
    "DARK_GREY": (80, 80, 80), "DARK_BLUE": (0, 0, 255), "LIGHT_BLUE": (0, 255, 255),
    "RED": (255, 0, 0), "ORANGE": (255, 170, 0), "YELLOW": (255, 255, 0),
    "PURPLE": (153, 0, 255), "GREEN": (0, 255, 0), "DARK_RED": (153, 50, 50),
    "GREY": (120, 80, 80),
}
TOKENS = {"K": "BLACK", "W": "FULL_WHITE", "WW": "WARM_WHITE", "DGY": "DARK_GREY",
          "DB": "DARK_BLUE", "LB": "LIGHT_BLUE", "R": "RED", "O": "ORANGE", "Y": "YELLOW",
          "P": "PURPLE", "GR": "GREEN", "DR": "DARK_RED", "GY": "GREY"}

# ---- tetris.h ids ----
I_PIECE, O_PIECE, S_PIECE, Z_PIECE, T_PIECE, L_PIECE, J_PIECE, GARBAGE = range(8)
EMPTY, GHOST, WALL, UNSELECTED_TEXT, OOB, SELECTED_TEXT, INACTIVE = 67, 61, 62, 62, 63, 64, -1
M_WIDTH, M_HEIGHT = 10, 23

SHAPE_COLOR = {I_PIECE: "LIGHT_BLUE", O_PIECE: "YELLOW", S_PIECE: "GREEN", Z_PIECE: "RED",
               T_PIECE: "PURPLE", L_PIECE: "ORANGE", J_PIECE: "DARK_BLUE", GARBAGE: "GREY",
               GHOST: "DARK_GREY", WALL: "FULL_WHITE", OOB: "DARK_RED", SELECTED_TEXT: "WARM_WHITE"}


def color_of(shape_id):
    return COL[SHAPE_COLOR.get(shape_id, "BLACK")]


def block(name):
    m = re.search(re.escape(name) + r"\s*=\s*\{(.*?)\n\};", src, re.S)
    return m.group(1)


def parse_image(name):
    rows = [l.strip() for l in block(name).splitlines() if l.strip().startswith("{")]
    img = []
    for r in rows:
        if "{{" in r:
            px = [tuple(int(v) for v in t.split(",")) for t in re.findall(r"\{(\d+,\s*\d+,\s*\d+)\}", r)]
        else:
            px = [COL[TOKENS[t]] for t in re.findall(r"[A-Z]+", r)]
        assert len(px) == 64, (name, len(px))
        img.append(px)
    assert len(img) == 64
    return img  # img[0] is the bottom row, like the framebuffer


background = parse_image("background[64][64][3]")
title_background = parse_image("title_background[64][64][3]")
font_widths = [int(v) for v in re.findall(r"\d+", re.search(r"font_widths\[45\] = \{(.*?)\};", src, re.S).group(1))]
font_mask = []
for line in block("font_mask[45][5][5]").splitlines():
    line = line.split("//")[0].strip()
    if not line.startswith("{{"):
        continue
    rows = []
    for g in re.findall(r"\{([^{}]*)\}", line):
        vals = [int(v) for v in g.split(",") if v.strip()]
        rows.append(vals + [0] * (5 - len(vals)))
    font_mask.append(rows + [[0] * 5] * (5 - len(rows)))
assert len(font_widths) == 45 and len(font_mask) == 45

# piece masks from tetris.c
tsrc = open(f"{REPO}/src/tetris.c", encoding="utf-8").read()
mblock = re.search(r"piece_masks\[7\]\[25\] = \{(.*?)\};", tsrc, re.S).group(1)
piece_masks = [[int(v) for v in m.split(",")] for m in re.findall(r"\{([^{}]*)\}", mblock)]
SIZES = {I_PIECE: 5, O_PIECE: 2}

# ---- framebuffer ----
fb = None


def set_px(y, x, shape_id):
    fb[y][x] = color_of(shape_id)


def set_block(y, x, shape_id):
    for dy in (0, 1):
        for dx in (0, 1):
            set_px(y + dy, x + dx, shape_id)


class Piece:
    def __init__(self, shape, x=0, y=0, rotation=0):
        self.shape, self.x, self.y = shape, x, y
        self.size = SIZES.get(shape, 3)
        self.mask = piece_masks[shape][: self.size * self.size]
        for _ in range(rotation):
            self.rotate_cw()

    def rotate_cw(self):  # tetris.c rotate(), cw branch
        n, old = self.size, self.mask
        new = [0] * (n * n)
        for y in range(n):
            for x in range(n):
                if old[y * n + x]:
                    new[((n - 1) - x) * n + y] = old[y * n + x]
        self.mask = new

    def cells(self):
        n = self.size
        return [(self.x + x, self.y + y) for y in range(n) for x in range(n) if self.mask[y * n + x]]


def render_piece(p, x_off, y_off, shape=None):
    shape = p.shape if shape is None else shape
    for (cx, cy) in p.cells():
        fy, fx = y_off + cy * 2, x_off + cx * 2
        if 0 <= fy < 64 and 0 <= fx < 64:
            set_block(fy, fx, shape)


def char_to_idx(c):
    if c.isdigit():
        return ord(c) - ord("0")
    c = c.upper()
    if "A" <= c <= "Z":
        return 10 + ord(c) - ord("A")
    return {":": 36, "!": 37, "+": 38, "<": 39, ">": 40, "?": 41, "^": 42, "_": 43, ".": 44, " ": -2}.get(c, -1)


def get_text_width(s):
    total = 0
    for i, ch in enumerate(s):
        idx = char_to_idx(ch)
        total += font_widths[idx] if idx >= 0 else 1
        if i + 1 < len(s) and not (ch == "L" and s[i + 1] == "T"):  # case-sensitive, as in C
            total += 1
    return total


def draw_text(s, x, y, justify, underline, add_arrow, shape_id):
    total_w = get_text_width(s)
    ox = x
    if justify == 0:
        ox = x - total_w // 2
    elif justify == 1:
        ox = x - total_w
    if add_arrow:
        ox -= 4
        s = ">" + s
    cursor = ox
    start_ul = end_ul = cursor
    for i, ch in enumerate(s):
        idx = char_to_idx(ch)
        if idx < 0:
            w = 1
        else:
            w = font_widths[idx]
            for row in range(5):
                fy = y + row
                for col in range(w):
                    if font_mask[idx][row][col] and 0 <= fy < 64 and 0 <= cursor + col < 64:
                        set_px(fy, cursor + col, shape_id)
                        end_ul = max(end_ul, cursor + col)
        cursor += w
        if i + 1 < len(s) and not (ch in "Ll" and s[i + 1] in "Tt"):
            cursor += 1
    if underline:
        for ux in range(start_ul, end_ul + 1):
            set_px(y - 2, ux, shape_id)


def save(path):
    img = Image.new("RGB", (64, 64))
    for y in range(64):
        for x in range(64):
            img.putpixel((x, 63 - y), fb[y][x])  # framebuffer row 63 is the top of the panel
    img.resize((64 * SCALE, 64 * SCALE), Image.NEAREST).save(path)


# =========================== title screen ===========================
fb = [list(r) for r in title_background]
cur_sel = 0
draw_text("singleplayer", 32, 23, 0, False, cur_sel == 0, SELECTED_TEXT if cur_sel == 0 else UNSELECTED_TEXT)
draw_text("multiplayer", 32, 15, 0, False, cur_sel == 1, SELECTED_TEXT if cur_sel == 1 else UNSELECTED_TEXT)
draw_text("options", 32, 7, 0, False, cur_sel == 2, SELECTED_TEXT if cur_sel == 2 else UNSELECTED_TEXT)
save(f"{OUT_DIR}/title screen example.png")

# =========================== multiplayer game ===========================
matrix = [[EMPTY] * M_WIDTH for _ in range(M_HEIGHT)]

# Garbage: older 3-line batch (gap x=3), then a newer 2-line batch (gap x=7) pushed in beneath it.
for y, gap in [(0, 7), (1, 7), (2, 3), (3, 3), (4, 3)]:
    for x in range(M_WIDTH):
        if x != gap:
            matrix[y][x] = GARBAGE

# Player stack, built from real tetromino placements: (shape, rotation, x, y) in tetris.c coordinates.
placements = [
    (O_PIECE, 0, 1, 5),   # (1..2, 5..6)
    (J_PIECE, 3, 3, 5),   # column 4 rows 5..7 + foot (3,5)
    (I_PIECE, 0, 4, 3),   # flat, (5..8,5): floor of the pit
    (J_PIECE, 2, 7, 5),   # (7..9,6) + (9,5)
    (S_PIECE, 1, 1, 6),   # (3,6),(3,7),(2,7),(2,8)
    (T_PIECE, 1, -1, 6),  # column 0 rows 6..8 + (1,7), overhanging the hole at (0,5)
    (T_PIECE, 0, 7, 6),   # (7..9,7) + (8,8)
]
for shape, rot, px, py in placements:
    p = Piece(shape, px, py, rot)
    for (cx, cy) in p.cells():
        assert 0 <= cx < M_WIDTH and 0 <= cy < M_HEIGHT, (shape, cx, cy)
        assert matrix[cy][cx] == EMPTY, ("overlap", shape, cx, cy)
        matrix[cy][cx] = shape

# No row may already be full (it would have been cleared).
for y in range(M_HEIGHT):
    assert any(matrix[y][x] == EMPTY for x in range(M_WIDTH)), ("full row", y)
# The 2-wide pit at x=5..6 spans rows 6..7; everything else in those rows is filled.
for y in (6, 7):
    assert [x for x in range(M_WIDTH) if matrix[y][x] == EMPTY] == [5, 6], y
for y in range(M_HEIGHT - 1, -1, -1):
    print(f"{y:2d} " + "".join("." if v == EMPTY else "IOSZTLJG"[v] for v in matrix[y]))


def colliding(p):
    for (cx, cy) in p.cells():
        if cx < 0 or cx >= M_WIDTH or cy < 0 or cy >= M_HEIGHT + 5:
            return True
        if matrix[cy][cx] != EMPTY:
            return True
    return False


# Active L piece, rotated clockwise (bar in column 5, foot at column 6), dropping foot-first into the pit.
active = Piece(L_PIECE, 4, 13, rotation=1)
assert not colliding(active)
ghost = Piece(L_PIECE, active.x, active.y, rotation=1)  # update_ghost(): copy + hard_drop
while not colliding(ghost):
    ghost.y -= 1
ghost.y += 1
assert ghost.y == 6, ghost.y
lines = sum(all(matrix[y][x] != EMPTY or (x, y) in ghost.cells() for x in range(M_WIDTH)) for y in range(M_HEIGHT))
print("lines completed by ghost placement:", lines)

held_piece_shape = T_PIECE
# 7-bag: current bag [Z, O, T, S, L | I, J], next bag [S, T, O, Z, J, I, L]; L (index 4) is active.
rand_bag = [Z_PIECE, O_PIECE, T_PIECE, S_PIECE, L_PIECE, I_PIECE, J_PIECE,
            S_PIECE, T_PIECE, O_PIECE, Z_PIECE, J_PIECE, I_PIECE, L_PIECE]
assert sorted(rand_bag[:7]) == sorted(rand_bag[7:]) == list(range(7))
rand_bag_loc = 5
garbage_queue = -3
score = 6814
cur_time = 112  # seconds

# render_frame()
fb = [list(r) for r in background]
MX, MY = 11, 18
for y in range(M_HEIGHT):
    for x in range(M_WIDTH):
        if matrix[y][x] == EMPTY:
            continue
        fy, fx = MY + y * 2, MX + x * 2
        if fy >= 64 or fx >= 64:
            continue
        set_block(fy, fx, matrix[y][x])
render_piece(ghost, MX, MY, GHOST)
render_piece(active, MX, MY)

# render_hold()
hx, hy = {I_PIECE: (41, 49), O_PIECE: (45, 52)}.get(held_piece_shape, (44, 50))
render_piece(Piece(held_piece_shape), hx, hy)

# render_next()
y_off = 43
for i in range(7):
    shape = rand_bag[(rand_bag_loc + i) % 14]
    if shape == I_PIECE:
        x_off = 41; y_off -= 6
    elif shape == O_PIECE:
        x_off = 45; y_off -= 4
    else:
        x_off = 44; y_off -= 6
    render_piece(Piece(shape), x_off, y_off)
    if shape == I_PIECE:
        y_off += 2
    elif shape == O_PIECE:
        y_off -= 2

# render_garbage_queue()
for y in range(17, 64):
    for x in range(7, 10):
        if y == 17 or x == 7:
            set_px(y, x, WALL)
drawn, gy = 0, 18
while gy < 64 and drawn < -garbage_queue:
    set_block(gy, 8, OOB)
    drawn += 1
    gy += 2

draw_text(f"{score:06d}", 20, 10, 0, False, False, UNSELECTED_TEXT)
draw_text(f"{cur_time // 60:02d}:{cur_time % 60:02d}", 20, 4, 0, False, False, SELECTED_TEXT)
save(f"{OUT_DIR}/multiplayer gameplay example.png")
print("done")
