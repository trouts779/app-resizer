"""Pure grid layout math for App Resizer. No Windows calls, so it can be tested anywhere.

A "rect" is a tuple (x, y, w, h) in physical screen pixels.
"""
from __future__ import annotations

from dataclasses import dataclass
from typing import Iterable

Rect = tuple[int, int, int, int]


@dataclass(frozen=True)
class Grid:
    cols: int
    rows: int

    def __post_init__(self):
        if self.cols < 1 or self.rows < 1:
            raise ValueError("grid needs at least 1 column and 1 row")

    @property
    def cells(self) -> int:
        return self.cols * self.rows

    def __str__(self) -> str:
        return f"{self.cols}x{self.rows}"


def parse_grid(text: str) -> Grid:
    """'3x2' -> Grid(3, 2). Accepts 'x', 'X' or '*'."""
    t = text.strip().lower().replace("*", "x")
    cols, rows = t.split("x")
    return Grid(int(cols), int(rows))


def cell_rects(area: Rect, grid: Grid, gap: int = 0) -> list[Rect]:
    """Split `area` into grid cells, row by row (left to right, top to bottom).

    Leftover pixels from integer division go to the last column/row so the grid
    always covers the whole area with no 1px holes.
    """
    ax, ay, aw, ah = area
    usable_w = aw - gap * (grid.cols + 1)
    usable_h = ah - gap * (grid.rows + 1)
    if usable_w < grid.cols or usable_h < grid.rows:
        raise ValueError("gap too large for this area")

    xs = _splits(usable_w, grid.cols)
    ys = _splits(usable_h, grid.rows)
    rects: list[Rect] = []
    y = ay + gap
    for h in ys:
        x = ax + gap
        for w in xs:
            rects.append((x, y, w, h))
            x += w + gap
        y += h + gap
    return rects


def _splits(total: int, parts: int) -> list[int]:
    base, extra = divmod(total, parts)
    return [base + (1 if i >= parts - extra else 0) for i in range(parts)]


def best_grid(count: int, area: Rect, aspect: float | None = 16 / 9,
              max_cols: int = 8, max_rows: int = 8) -> Grid:
    """Choose the grid that shows `count` windows biggest.

    With an `aspect` (e.g. 16/9 for games), score each grid by the area of the
    largest rectangle of that aspect that fits in one cell, so 6 windows on
    1920x1080 give 3x2 (640x540 cells) rather than 2x3 (960x360 cells).
    With aspect=None, score by raw cell area, then prefer squarer cells.
    Ties go to fewer empty cells, then to more columns than rows.
    """
    if count < 1:
        return Grid(1, 1)
    _, _, aw, ah = area
    best: tuple[int, int, int, Grid] | None = None
    for cols in range(1, max_cols + 1):
        for rows in range(1, max_rows + 1):
            if cols * rows < count:
                continue
            # skip grids with a whole empty row or column
            if (cols - 1) * rows >= count or cols * (rows - 1) >= count:
                continue
            cw, ch = aw / cols, ah / rows
            if aspect:
                score = min(cw, ch * aspect) * min(ch, cw / aspect)
            else:
                score = cw * ch * (min(cw, ch) / max(cw, ch))
            # round so float noise can't break ties; then fewer empty cells, then side-by-side
            key = (round(score), -(cols * rows - count), cols - rows, Grid(cols, rows))
            if best is None or key[:3] > best[:3]:
                best = key
    if best is None:  # count bigger than max grid; fall back to a near-square grid
        import math
        cols = math.ceil(math.sqrt(count))
        return Grid(cols, math.ceil(count / cols))
    return best[3]


def assign(windows: Iterable, area: Rect, grid: Grid, gap: int = 0,
           start_cell: int = 0) -> list[tuple[object, Rect]]:
    """Pair windows with cells in order. Extra windows beyond the grid are left out."""
    cells = cell_rects(area, grid, gap)[start_cell:]
    return list(zip(windows, cells))


def order_by_position(items: list, rect_of) -> list:
    """Sort windows by current position (top to bottom, then left to right),
    so re-tiling keeps windows roughly where the user already had them."""
    def key(item):
        x, y, w, h = rect_of(item)
        return (round((y + h / 2) / 100), x + w / 2)
    return sorted(items, key=key)
