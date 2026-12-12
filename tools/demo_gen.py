"""Plans the idle demo's game and writes it to src/demo_script.h.

The game rules here copy src/tetris.c (piece masks, rotation and kicks, spawning, T-spin detection,
line clears): change them together. Each placement is made the way src/demo.c plays it back: hold
right after the piece appears, rotations then moves while it falls from the top, then once it has
landed, more moves and rotations (tucks and spins), each one let fall back to rest.

The story is a list of segments, each a board to build and the placements that cash it in. A
search fills each board, choosing every piece itself (the ones seen least lately first, so the
next queue looks shuffled); a 7-piece bag made it far too slow. Hold is added afterwards: each
key piece (the I for a Tetris, the T for a spin) is held a few placements early, and the sequence
is built to make that work. The whole game is then replayed from the sequence and inputs alone and
checked against the plan.

Seeds are separate searches, run several at once; each uses about 100 MB.

    py tools/demo_gen.py            plan, check and write the header
    py tools/demo_gen.py --jobs=N   N searches at once (default up to 4)
    py tools/demo_gen.py --show     also print every board
"""

import multiprocessing
import os
import random
import sys
import time
from pathlib import Path

W, H = 10, 28
I, O, S, Z, T, L, J = range(7)
NAMES = "IOSZTLJ"

#from tetris.c: piece_masks, bottom left to top right
MASKS = [
    [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0],
    [1, 1, 1, 1],
    [0, 0, 0, 1, 1, 0, 0, 1, 1],
    [0, 0, 0, 0, 1, 1, 1, 1, 0],
    [0, 0, 0, 1, 1, 1, 0, 1, 0],
    [0, 0, 0, 1, 1, 1, 0, 0, 1],
    [0, 0, 0, 1, 1, 1, 1, 0, 0],
]
SIZES = [5, 2, 3, 3, 3, 3, 3]
SPAWN = [(2, 18), (4, 20), (3, 19), (3, 19), (3, 19), (3, 19), (3, 19)]

OFFSETS = [
    [(0, 0)] * 5,
    [(0, 0), (1, 0), (1, -1), (0, 2), (1, 2)],
    [(0, 0)] * 5,
    [(0, 0), (-1, 0), (-1, -1), (0, 2), (-1, 2)],
]
I_BASE = [(0, -1), (1, 0), (-1, 0), (0, -1), (0, 1), (-1, 0), (1, 0), (0, 1)]
I_KICKS = [
    [(0, 0), (2, 0), (-1, 0), (-1, 2), (2, -1)],
    [(0, 0), (-2, 0), (1, 0), (1, 2), (-2, -1)],
    [(0, 0), (2, 0), (-1, 0), (2, 1), (-1, -2)],
    [(0, 0), (-1, 0), (2, 0), (-1, 2), (2, -1)],
    [(0, 0), (-2, 0), (1, 0), (-2, 1), (1, -1)],
    [(0, 0), (2, 0), (-1, 0), (2, 1), (-1, -1)],
    [(0, 0), (1, 0), (-2, 0), (1, 2), (-2, -1)],
    [(0, 0), (-2, 0), (1, 0), (-2, 1), (1, -2)],
]
CORNERS = [(-1, 1), (1, 1), (1, -1), (-1, -1)]

#playback timing, as in demo.c and input.c: taps PACE_MS apart, a held direction moving at once,
#then after DAS_MS, then every ARR_MS; rows falling every ROW_MS at gravity 12
PACE_MS = 50
DAS_MS = 167
ARR_MS = 33
ROW_MS = 28


def rotate_mask(cells, size, cw):
    return [(y, size - 1 - x) if cw else (size - 1 - y, x) for x, y in cells]


def make_shapes():
    shapes = []
    for p in range(7):
        n = SIZES[p]
        cells = [(i % n, i // n) for i, v in enumerate(MASKS[p]) if v]
        rots = [cells]
        for _ in range(3):
            rots.append(rotate_mask(rots[-1], n, True))
        shapes.append([tuple(sorted(r)) for r in rots])
    return shapes


SHAPES = make_shapes()


class Board:
    """Rows as bitmasks, bit x = column x, row 0 at the bottom."""

    def __init__(self, rows=None):
        self.rows = list(rows) if rows else [0] * H

    def copy(self):
        return Board(self.rows)

    def key(self):
        return tuple(self.rows)

    def filled(self, x, y):
        return x < 0 or x >= W or y < 0 or y >= H or (self.rows[y] >> x) & 1

    def fits(self, p, r, x, y):
        return not any(self.filled(x + cx, y + cy) for cx, cy in SHAPES[p][r])

    def lock(self, cells):
        for x, y in cells:
            self.rows[y] |= 1 << x

    def clear(self):
        """Removes full rows; returns how many."""
        kept = [r for r in self.rows if r != (1 << W) - 1]
        n = H - len(kept)
        self.rows = kept + [0] * n
        return n

    def height(self):
        for y in range(H - 1, -1, -1):
            if self.rows[y]:
                return y + 1
        return 0

    def empty(self):
        return not any(self.rows)

    def show(self, extra=(), rows=None):
        top = rows if rows else max(self.height(), max((y for _, y in extra), default=-1) + 1, 1)
        lines = []
        for y in range(top - 1, -1, -1):
            lines.append("".join("@" if (x, y) in extra else "#" if self.filled(x, y) else "." for x in range(W)))
        return "\n".join(lines)


def cells_of(p, r, x, y):
    return frozenset((x + cx, y + cy) for cx, cy in SHAPES[p][r])


def rotate(board, p, r, x, y, cw):
    """tetris.c rotate(): the new state and kick used, or None."""
    if p == O:
        return None
    target = (r + (1 if cw else -1)) % 4
    ti = r * 2 + cw
    for k in range(5):
        if p == I:
            dx = I_BASE[ti][0] + I_KICKS[ti][k][0]
            dy = I_BASE[ti][1] + I_KICKS[ti][k][1]
        else:
            dx = OFFSETS[r][k][0] - OFFSETS[target][k][0]
            dy = OFFSETS[r][k][1] - OFFSETS[target][k][1]
        if board.fits(p, target, x + dx, y + dy):
            return target, x + dx, y + dy, k
    return None


def rest(board, p, r, x, y):
    while board.fits(p, r, x, y - 1):
        y -= 1
    return y


def spawn(board, p):
    x, y = SPAWN[p]
    if board.fits(p, 0, x, y - 1):
        y -= 1  #the row it drops at once
    return x, y


def band_ok(board, p, r, x, y, until_ms):
    """Free at every height gravity could have it at, from its spawn height to until_ms after it
    appeared (a row of slack each for the first drop's timing and the frame rate)."""
    fall = until_ms // ROW_MS + 2
    return all(board.fits(p, r, x, y - d) for d in range(fall + 1))


def tspin_type(board, r, x, y, last_rot, kick):
    """tetris.c detect_tspin(), for a T at rest, before it locks."""
    if not last_rot:
        return 0
    cx, cy = x + 1, y + 1
    occ = [board.filled(cx + dx, cy + dy) for dx, dy in CORNERS]
    front = occ[r] + occ[(r + 1) % 4]
    back = occ[(r + 2) % 4] + occ[(r + 3) % 4]
    if front + back < 3:
        return 0
    return 2 if front == 2 or kick == 4 else 1


TOP_ROTS = {0: "", 1: "c", 2: "cc", 3: "a"}


def move_ms(start_ms, n):
    """When the nth move (from 0) of a held direction happens."""
    return start_ms + (0 if n == 0 else DAS_MS + (n - 1) * ARR_MS)


def placements(board, p, max_bottom):
    """Everything piece p can end up as, from the moment it appears: {cells: [(inputs, tspin)]},
    shortest first. inputs: rotation taps (c/a, cw/ccw) and a held direction (< or > per column)
    while it falls, then '|', then taps once it has landed (l/r move, c/a rotate)."""
    found = {}
    sx, sy = spawn(board, p)
    starts = []
    for r, rot_inputs in TOP_ROTS.items():
        if p == O and r:
            continue
        state = (0, sx, sy)
        ok = True
        for i, ch in enumerate(rot_inputs):
            res = rotate(board, p, *state, ch == "c")
            if res is None or res[3] != 0:
                ok = False
                break
            state = res[:3]
            if not band_ok(board, p, *state, (i + 1) * PACE_MS):
                ok = False
                break
        if not ok:
            continue
        start_ms = len(rot_inputs) * PACE_MS
        for direction in (-1, 1):
            rr, x, y = state
            n = 0
            starts.append((rot_inputs, (rr, x, rest(board, p, rr, x, y))))
            while True:
                nx = x + direction
                #where it can be when the move happens, then (unless it stops there) until the next
                if not band_ok(board, p, rr, nx, y, move_ms(start_ms, n)):
                    break
                x = nx
                n += 1
                starts.append((rot_inputs + (">" if direction > 0 else "<") * n, (rr, x, rest(board, p, rr, x, y))))
                if not band_ok(board, p, rr, x, y, move_ms(start_ms, n)):
                    break
    #landed phase: breadth first over resting states
    seen = {}
    frontier = []
    for top, st in starts:
        key = (st, False, False)
        if key not in seen or len(seen[key]) > len(top) + 1:
            seen[key] = top + "|"
            frontier.append(key)
    depth = 0
    while True:
        for key in frontier:
            (r, x, y), last_rot, kick4 = key
            inputs = seen[key]
            cells = cells_of(p, r, x, y)
            ts = tspin_type(board, r, x, y, last_rot, 4 if kick4 else 0) if p == T else 0
            found.setdefault(cells, []).append((inputs, ts))
        if depth == max_bottom:
            break
        depth += 1
        nxt = []
        for key in frontier:
            (r, x, y), _, _ = key
            inputs = seen[key]
            for ch in "lrca":
                if ch in "lr":
                    nx = x + (1 if ch == "r" else -1)
                    if not board.fits(p, r, nx, y):
                        continue
                    ny = rest(board, p, r, nx, y)
                    nk = ((r, nx, ny), False, False)
                else:
                    res = rotate(board, p, r, x, y, ch == "c")
                    if res is None:
                        continue
                    nr, nx, ny0, k = res
                    ny = rest(board, p, nr, nx, ny0)
                    nk = ((nr, nx, ny), ny == ny0, ny == ny0 and k == 4)
                if nk not in seen:
                    seen[nk] = inputs + ch
                    nxt.append(nk)
        frontier = nxt
    for cells in found:
        found[cells].sort(key=plan_cost)
    return found


def plan_cost(entry):
    """Fewest landed inputs, then fewest in all."""
    inputs = entry[0]
    return (len(inputs.split("|")[1]), len(inputs))


_cache = {}
CACHE_MAX = 5000  #boards' placements kept; past that it starts over (memory)


def cached_placements(board, p, max_bottom):
    key = (board.key(), p, max_bottom)
    if key not in _cache:
        if len(_cache) >= CACHE_MAX:
            _cache.clear()
        _cache[key] = placements(board, p, max_bottom)
    return _cache[key]


def board_cells(board):
    return frozenset((x, y) for y in range(H) for x in range(W) if (board.rows[y] >> x) & 1)


def components_ok(need):
    """Every separate area left to fill must take a whole number of pieces."""
    left = set(need)
    while left:
        stack = [left.pop()]
        size = 1
        while stack:
            x, y = stack.pop()
            for n in ((x + 1, y), (x - 1, y), (x, y + 1), (x, y - 1)):
                if n in left:
                    left.remove(n)
                    stack.append(n)
                    size += 1
        if size % 4:
            return False
    return True


class Step:
    def __init__(self, piece, inputs, cells, lines, tspin, key=False):
        self.piece = piece      #the piece placed
        self.inputs = inputs
        self.cells = cells
        self.lines = lines
        self.tspin = tspin
        self.key = key          #what the segment builds up to
        self.held = False       #hold pressed first, decided once the whole game is planned


RECENT = 6  #pieces looked back on for variety


def piece_order(recent, rng):
    """Every piece, the ones seen least lately first, so the queue looks shuffled."""
    order = list(range(7))
    rng.shuffle(order)
    order.sort(key=lambda p: (recent[-2:].count(p) * 10 + recent.count(p)))
    return order


BRANCH = 4  #placements tried per piece, best first


def has_holes(board):
    """An empty cell with something above it."""
    for x in range(W):
        seen = False
        for y in range(board.height() - 1, -1, -1):
            if (board.rows[y] >> x) & 1:
                seen = True
            elif seen:
                return True
    return False


def covered(board, need, holes_ok):
    """A cell still to fill has something above it: only a tuck could reach it."""
    for x, y in need:
        if (x, y) in holes_ok:
            continue
        for yy in range(y + 1, H):
            if (board.rows[yy] >> x) & 1:
                return True
    return False


class Spec:
    """A board to build: every cell of need, any of optional (without leaving holes, other than
    holes_ok), then the keys: (piece, cells, lines, tspin) played in order. final_ok(board) has
    the last word on where it ends."""

    def __init__(self, need, keys=(), optional=frozenset(), holes_ok=frozenset(), final_ok=None, max_extra=3, budget=1000):
        self.need = frozenset(need)
        self.keys = tuple(keys)
        self.optional = frozenset(optional)
        self.holes_ok = frozenset(holes_ok)
        self.final_ok = final_ok
        self.max_extra = max_extra  #placements using only optional cells
        self.budget = budget        #search nodes before giving up on it


class Search:
    """The pieces are ours to choose: any piece can come next."""

    def __init__(self, rng, max_bottom=0):
        self.rng = rng
        self.max_bottom = max_bottom
        self.failed = set()
        self.nodes = 0

    def fill(self, board, spec, recent, budget=1000):
        """Builds spec on board: (steps, board) or None.

        First bottom up, always covering the lowest empty cell of need, then in any order."""
        have = board_cells(board)
        need = spec.need - have
        optional = spec.optional - have - spec.need
        if not optional and not components_ok(need):
            return None
        self.spec = spec
        #cells already under something (a T-spin triple's overhang leaves one): filled by a tuck
        self.tucks = frozenset(xy for xy in need if covered(board, {xy}, frozenset()))
        self.bottom = 2 if self.tucks else self.max_bottom
        for self.flexible in (False, True):
            self.nodes = 0
            self.budget = budget
            self.failed = set()
            res = self._fill(board, need, optional, 0, tuple(recent), spec.keys)
            if res:
                return res
        return None

    def _no_holes(self, board, cells):
        for x, y in cells:
            below = (x, y - 1)
            if y > 0 and below not in cells and not board.filled(*below) and below not in self.spec.holes_ok | self.tucks:
                return False
        return True

    def _fill(self, board, need, optional, extra, recent, keys):
        """need left to fill, optional cells still free, extra: placements so far in optional
        cells only."""
        self.nodes += 1
        if self.nodes > self.budget:
            return None
        state = (board.key(), need, optional, extra, keys)
        if state in self.failed:
            return None

        if not need and not keys:
            if self.spec.final_ok is None or self.spec.final_ok(board):
                return [], board
            self.failed.add(state)
            return None

        if need:
            c = min(need, key=lambda xy: (xy[1], xy[0]))
            room = need | optional
            for p in piece_order(recent, self.rng):
                pl = cached_placements(board, p, self.bottom)
                options = []
                for cells, plans in pl.items():
                    if not cells <= room:
                        continue
                    if not self.flexible and c not in cells:
                        continue
                    uses_need = bool(cells & need)
                    if not uses_need and extra >= self.spec.max_extra:
                        continue
                    plain = [e for e in plans if e[1] == 0]
                    if not plain or (optional and not self._no_holes(board, cells)):
                        continue
                    low = min(y for _, y in cells)
                    options.append(((not uses_need, low, -len(cells & need), plan_cost(plain[0])), cells, plain, uses_need))
                options.sort(key=lambda o: o[0])
                for _, cells, plain, uses_need in options[:BRANCH]:
                    b = board.copy()
                    b.lock(cells)
                    if b.clear():
                        continue
                    rest_need = need - cells
                    if not optional and not components_ok(rest_need):
                        continue
                    if covered(b, rest_need, self.spec.holes_ok | self.tucks):
                        continue
                    sub = self._fill(b, rest_need, optional - cells, extra + (not uses_need), (recent + (p,))[-RECENT:], keys)
                    if sub:
                        steps, fb = sub
                        return [Step(p, plain[0][0], cells, 0, 0)] + steps, fb
        else:
            kp, kcells, klines, ktspin = keys[0]
            pl = cached_placements(board, kp, 4)
            plans = [e for e in pl.get(kcells, []) if e[1] == ktspin]
            if plans:
                b = board.copy()
                b.lock(kcells)
                if b.clear() == klines:
                    sub = self._fill(b, need, frozenset(), extra, (recent + (kp,))[-RECENT:], keys[1:])
                    if sub:
                        steps, fb = sub
                        return [Step(kp, plans[0][0], kcells, klines, ktspin, key=True)] + steps, fb

        self.failed.add(state)
        return None

    def combos(self, board, recent, max_n, min_n, max_height):
        """Runs of placements that each clear lines, longest first: (steps, board)."""
        def rec(board, recent, n):
            if n < max_n:
                options = []
                for p in piece_order(recent, self.rng):
                    for cells, plans in cached_placements(board, p, self.max_bottom).items():
                        plain = [e for e in plans if e[1] == 0]
                        if not plain:
                            continue
                        b = board.copy()
                        b.lock(cells)
                        lines = b.clear()
                        if lines:
                            options.append(((lines, b.height(), plan_cost(plain[0])), p, cells, plain, lines, b))
                options.sort(key=lambda o: o[0])
                for _, p, cells, plain, lines, b in options[:3]:
                    for steps, fb in rec(b, (recent + (p,))[-RECENT:], n + 1):
                        yield [Step(p, plain[0][0], cells, lines, 0)] + steps, fb
            if n >= min_n and board.height() <= max_height and not has_holes(board):
                yield [], board
        return rec(board, tuple(recent), 0)


#the story: each segment is a board to build, and the placements that cash it in
def full_rows(n):
    return {(x, y) for x in range(W) for y in range(n)}


def above(have, y0):
    return {xy for xy in have if xy[1] >= y0}


DOUBLE_O = frozenset({(8, 0), (9, 0), (8, 1), (9, 1)})


def left_something(board):
    """Not a perfect clear: that's for the end."""
    return not board.empty()


def double_specs(have):
    #a row on top stays behind
    for s in range(5):
        yield Spec(full_rows(2) - DOUBLE_O | {(x, 2) for x in range(s, s + 4)}, ((O, DOUBLE_O, 2, 0),), max_extra=0)


TETRIS_I = frozenset((9, y) for y in range(4))


def stack_specs(have):
    #8 rows by the well for two Tetrises, and on top whatever stays behind
    yield Spec({(x, y) for x in range(9) for y in range(8)}, ((I, TETRIS_I, 4, 0), (I, TETRIS_I, 4, 0)),
               optional={(x, 8) for x in range(9)}, final_ok=left_something, max_extra=2)


def tetris_ready(board):
    """Clean and low, away from the well: a 4-row stack for a Tetris can go on it."""
    cells = board_cells(board)
    return board.height() <= 3 and not has_holes(board) and not any(x == 9 for x, _ in cells)


def pc_ready(board):
    """A 4-row perfect clear with a Tetris can take it from here."""
    cells = board_cells(board)
    return len(cells) % 4 == 0 and not has_holes(board) and not any(x == 9 or y >= 4 for x, y in cells)


def tetris_specs(have):
    #4 rows by the well, and on top what the perfect clear will start from
    yield Spec({(x, y) for x in range(9) for y in range(4)}, ((I, TETRIS_I, 4, 0),),
               optional={(x, y) for x in range(9) for y in range(4, 6)}, final_ok=pc_ready, max_extra=2)


def tsd_specs(have, final_ok=None):
    """T pointing down into rows 0-1 under an overhang on one side; anything stacked cleanly
    above rows 0-1, but the T's way in (its column and the open side's) left clear."""
    out = []
    for c in range(1, 9):
        t = frozenset({(c - 1, 1), (c, 1), (c + 1, 1), (c, 0)})
        if have & t:
            continue
        for over in (-1, 1):
            clear = {(x, y) for x in (c, c - over) for y in range(2, H)}
            if have & clear:
                continue
            need = (full_rows(2) - t) | {(c + over, 2)}
            optional = {(x, y) for x in range(W) for y in range(2, 5)} - clear
            #after the combo most can't end where the perfect clear needs: those give up sooner
            budget = 300 if final_ok else 1000
            out.append((abs(c - 4.5), Spec(need, ((T, t, 2, 2),), optional, t, final_ok, budget=budget)))
    out.sort(key=lambda o: o[0])
    return [s for _, s in out]


def tst_specs(have):
    """T upright filling a column of rows 0-2, its nub to one side; on the other side a tower
    hanging over the column at row 4. The T comes down on the nub side, lands on row 3 and slides
    in under the overhang, so that side stays clear above row 2."""
    out = []
    for c in range(1, 9):
        for nub_side in (-1, 1):
            nub = c + nub_side
            d = -nub_side
            if not 0 <= nub < W or not 0 <= c + d < W:
                continue
            t = frozenset({(c, 0), (c, 1), (c, 2), (nub, 1)})
            ledge = {(c + nub_side * i, y) for i in range(1, 4) for y in range(3, H) if 0 <= c + nub_side * i < W}
            clear = ledge | {(c, 3)}
            if have & (t | clear):
                continue
            need = (full_rows(3) - t) | {(c, 4), (c + d, 3), (c + d, 4)}
            optional = {(x, y) for x in range(W) for y in range(3, 6)} - clear - need
            out.append((abs(c - 4.5), Spec(need, ((T, t, 3, 2),), optional, t | {(c, 3)})))
    out.sort(key=lambda o: o[0])
    return [s for _, s in out]


def combo_setup_specs(have):
    """Everything but a 3-wide well built up, the well left for the combo: by a wall if what's
    there allows, else wherever it does."""
    for start in (0, 7, 1, 6, 2, 5, 3, 4):
        well = range(start, start + 3)
        if any(x in well for x, _ in have):
            continue
        walls = {(x, y) for x in range(W) for y in range(5) if x not in well}
        need = {(x, y) for x, y in walls if y < 4}
        yield Spec(need, optional=walls - need, max_extra=4)


def pc_specs(have):
    yield Spec({(x, y) for x in range(9) for y in range(4)}, ((I, TETRIS_I, 4, 0),), max_extra=0)


SEGMENTS = [
    ("double", double_specs),
    ("double tetris", stack_specs),
    ("t-spin double", tsd_specs),
    ("t-spin triple", tst_specs),
    ("combo setup", combo_setup_specs),
    ("combo", None),
    ("t-spin double 2", lambda have: tsd_specs(have, tetris_ready)),
    ("tetris", tetris_specs),
    ("perfect clear", pc_specs),
]
MAX_VARIANTS = 16
ATTEMPTS = 2       #differently ordered solutions of each board
TIME_LIMIT_S = 120


class OutOfTime(Exception):
    pass


def plan_story(seed):
    master = random.Random(seed)
    deadline = time.time() + TIME_LIMIT_S
    deepest = [0]

    def rec(i, board, recent):
        if time.time() > deadline:
            raise OutOfTime
        if i > deepest[0]:
            deepest[0] = i
            print(f"seed {seed}: reached {SEGMENTS[i][0] if i < len(SEGMENTS) else 'the end'}", flush=True)
        if i == len(SEGMENTS):
            return [] if board.empty() else None
        name, specs = SEGMENTS[i]
        if specs is None:
            search = Search(random.Random(master.random()))
            for tries, (steps, b) in enumerate(search.combos(board, recent, 6, 3, 2)):
                if tries > 20:
                    break
                sub = rec(i + 1, b, (recent + tuple(s.piece for s in steps))[-RECENT:])
                if sub is not None:
                    return [(name, steps)] + sub
            return None
        have = board_cells(board)
        tried = 0
        for spec in specs(have):
            if not have <= spec.need | spec.optional:
                continue
            tried += 1
            if tried > MAX_VARIANTS:
                break
            ends = set()
            for _ in range(ATTEMPTS):
                search = Search(random.Random(master.random()))
                res = search.fill(board, spec, recent, spec.budget)
                if not res:
                    break
                steps, b = res
                if b.key() in ends:
                    continue
                ends.add(b.key())
                sub = rec(i + 1, b, (recent + tuple(s.piece for s in steps))[-RECENT:])
                if sub is not None:
                    return [(name, steps)] + sub
        return None

    try:
        return rec(0, Board(), ())
    except OutOfTime:
        print(f"seed {seed}: out of time")
        return None


HOLD_AHEAD = (3, 6)  #a key piece is held this many placements before it's played


def plan_holds(steps, rng):
    """Picks where hold is pressed and builds the piece sequence that makes it work. Each key
    piece (the I for a Tetris, the T for a spin) is held a few placements ahead and played from
    hold. Hold is pressed at h1 < h2 < ...: at each one the held piece is played and the new
    piece held, so the new piece must be the one played at the next hold. It loops: it starts
    with h1's piece in hold and the last hold puts that back, as the end shows. Returns the
    sequence, one piece per placement, and the piece in hold at the start."""
    holds = []
    for k, s in enumerate(steps):
        if not s.key:
            continue
        lo = max(holds[-1] + 1 if holds else 0, k - HOLD_AHEAD[1])
        early = [j for j in range(lo, k - HOLD_AHEAD[0] + 1) if not steps[j].key]
        if early and (not holds or holds[-1] < early[0]):
            holds.append(rng.choice(early))
        if not holds or holds[-1] < k:
            holds.append(k)

    assert holds, "nothing to hold"
    for h in holds:
        steps[h].held = True
    nxt = {h: holds[(i + 1) % len(holds)] for i, h in enumerate(holds)}
    seq = [steps[nxt[i]].piece if s.held else s.piece for i, s in enumerate(steps)]
    return seq, steps[holds[0]].piece

def captions(lines, tspin, b2b_bonus, combo, perfect):
    """The caption lines the demo shows for a clear, as graphics.c show_clear_caption()."""
    if not lines:
        return []
    name = ["", "SINGLE", "DOUBLE", "TRIPLE", "TETRIS"][lines]
    if perfect:
        return ["PERFECT", "CLEAR"]
    out = ["T-SPIN", name] if tspin else [name]
    if b2b_bonus:
        out = [s + " (b2b)" for s in out]  #yellow on the panel
    if combo > 0:
        out.append(f"COMBO {combo}")
    return out[:2]


def replay(seq, plans, hold):
    """Plays the plan from scratch with nothing but the sequence, the input strings and the
    piece in hold, as demo.c will. Returns [(cells, caption lines)] per placement, the time it
    takes (ms), and the board and hold at the end."""
    board = Board()
    pos = 0
    b2b = False
    combo = -1
    out = []
    total_ms = 0
    for plan in plans:
        cur = seq[pos]
        pos += 1
        if plan.startswith("H"):
            total_ms += 100  #the swapped piece appears after the spawn delay
            if hold is None:
                hold, cur = cur, seq[pos]
                pos += 1
            else:
                hold, cur = cur, hold
            plan = plan[1:]
        top, landed = plan.split("|")
        x, y = spawn(board, cur)
        r = 0
        t = 0
        for ch in top:
            if ch in "ca":
                res = rotate(board, cur, r, x, y, ch == "c")
                assert res and res[3] == 0, "rotation at the top kicked"
                r, x, y = res[:3]
                t += PACE_MS
                assert band_ok(board, cur, r, x, y, t), "rotated into the stack"
        moves = top.replace("c", "").replace("a", "")
        for n, ch in enumerate(moves):
            nx = x + (1 if ch == ">" else -1)
            assert band_ok(board, cur, r, nx, y, move_ms(t, n)), "slid into the stack"
            x = nx
        moved_ms = move_ms(t, len(moves) - 1) if moves else t
        y0 = y
        y = rest(board, cur, r, x, y)
        total_ms += max(moved_ms, (y0 - y) * ROW_MS)
        last_rot, kick = False, 0
        for ch in landed:
            total_ms += PACE_MS
            if ch in "lr":
                nx = x + (1 if ch == "r" else -1)
                assert board.fits(cur, r, nx, y), "landed move blocked"
                x = nx
                y2 = rest(board, cur, r, x, y)
                last_rot = False
            else:
                res = rotate(board, cur, r, x, y, ch == "c")
                assert res, "landed rotation failed"
                r, x, y, kick = res
                y2 = rest(board, cur, r, x, y)
                last_rot = y2 == y
            total_ms += (y - y2) * ROW_MS
            y = y2
        ts = tspin_type(board, r, x, y, last_rot, kick) if cur == T else 0
        cells = cells_of(cur, r, x, y)
        board.lock(cells)
        lines = board.clear()
        total_ms += 100 + LOCK_MS  #spawn delay, then the lock delay
        #as tetris.c update_clear()
        qualifies = bool(lines) and (lines == 4 or ts > 0)
        bonus = qualifies and b2b
        if qualifies:
            b2b = True
        elif lines:
            b2b = False
        combo = combo + 1 if lines else -1
        out.append((cells, captions(lines, ts, bonus, combo, lines and board.empty())))
    return out, total_ms, board, hold


LOCK_MS = 500  #tetris.c LOCK_DOWN_TIMER


def write_header(path, seq, plans, hold):
    lines = [
        "//generated by tools/demo_gen.py: edit and run that instead",
        "#pragma once",
        "#include <stdint.h>",
        "",
        "//it loops: this is in hold at the start and again at the end, and the pieces wrap around",
        f"#define DEMO_HOLD {hold}",
        f"#define DEMO_PIECES {len(seq)}",
        "static const uint8_t demo_pieces[DEMO_PIECES] = {",
    ]
    for i in range(0, len(seq), 14):
        lines.append("    " + " ".join(f"{p}," for p in seq[i:i + 14]))
    lines += [
        "};",
        "",
        "//per placement: H hold first; while it falls c/a rotate cw/ccw, < > hold a direction a",
        "//column each; | then once landed, l r c a taps",
        f"#define DEMO_STEPS {len(plans)}",
        "static const char *const demo_steps[DEMO_STEPS] = {",
    ]
    for i in range(0, len(plans), 8):
        lines.append("    " + " ".join(f'"{p}",' for p in plans[i:i + 8]))
    lines += ["};", ""]
    Path(path).write_text("\n".join(lines), newline="\n")


def seed_story(seed):
    return seed, plan_story(seed)


def main():
    show = "--show" in sys.argv
    jobs = int(next((a.split("=")[1] for a in sys.argv if a.startswith("--jobs=")), min(4, max(1, os.cpu_count() - 1))))
    only = next((int(a.split("=")[1]) for a in sys.argv if a.startswith("--seed=")), None)
    if only is not None:
        seed, story = seed_story(only)
        if not story:
            sys.exit(f"seed {only} found nothing")
    else:
        #seeds are separate searches: several at once, the first story found wins
        with multiprocessing.Pool(jobs) as pool:
            for seed, story in pool.imap_unordered(seed_story, range(1, 200)):
                if story:
                    pool.terminate()
                    break
            else:
                sys.exit("no story found")

    steps = [s for _, seg in story for s in seg]
    rng = random.Random(seed)
    seq, start_hold = plan_holds(steps, rng)
    plans = [("H" if s.held else "") + s.inputs for s in steps]

    results, total_ms, board, end_hold = replay(seq, plans, start_hold)
    assert board.empty(), "doesn't end in a perfect clear"
    assert end_hold == start_hold, "doesn't end with the hold it starts with"
    expected = [s.cells for s in steps]
    for i, ((cells, caps), want) in enumerate(zip(results, expected)):
        assert cells == want, f"placement {i} landed elsewhere"

    i = 0
    check = Board()
    for name, seg in story:
        print(f"== {name}: {len(seg)} pieces")
        for s in seg:
            cells, caps = results[i]
            if show:
                print(f"{NAMES[s.piece]} {'H' if s.held else ' '} {s.inputs:12} {' / '.join(caps)}")
                print(check.show(extra=cells))
                print()
            elif caps:
                print(f"   {' / '.join(caps)}")
            check.lock(cells)
            check.clear()
            i += 1
    holds = sum(s.held for s in steps)
    print(f"{len(steps)} placements, {holds} with hold, about {total_ms / 1000:.0f} s, seed {seed}")

    write_header(Path(__file__).resolve().parent.parent / "src" / "demo_script.h", seq, plans, start_hold)


if __name__ == "__main__":
    main()
