import unittest
import grid_layout as gl

SCREEN = (0, 0, 1920, 1080)
WORK = (0, 0, 1920, 1040)  # taskbar 40px


class T(unittest.TestCase):
    def test_parse(self):
        self.assertEqual(gl.parse_grid("3x2"), gl.Grid(3, 2))
        self.assertEqual(gl.parse_grid(" 3 X 3 ".replace(" ", "")), gl.Grid(3, 3))

    def test_cells_cover_screen_no_overlap(self):
        for g in [gl.Grid(3, 3), gl.Grid(3, 2), gl.Grid(7, 5)]:
            cells = gl.cell_rects(SCREEN, g)
            self.assertEqual(len(cells), g.cells)
            self.assertEqual(sum(w * h for _, _, w, h in cells), 1920 * 1080)
            last = cells[-1]
            self.assertEqual((last[0] + last[2], last[1] + last[3]), (1920, 1080))

    def test_gap(self):
        cells = gl.cell_rects(SCREEN, gl.Grid(2, 2), gap=10)
        self.assertEqual(cells[0], (10, 10, 945, 525))
        self.assertEqual(cells[3], (965, 545, 945, 525))

    def test_offset_monitor(self):
        cells = gl.cell_rects((1920, 0, 1920, 1080), gl.Grid(2, 1))
        self.assertEqual(cells, [(1920, 0, 960, 1080), (2880, 0, 960, 1080)])

    def test_best_grid_roblox(self):
        expect = {1: (1, 1), 2: (2, 1), 3: (2, 2), 4: (2, 2), 5: (3, 2), 6: (3, 2), 9: (3, 3)}
        for n, g in expect.items():
            self.assertEqual(gl.best_grid(n, SCREEN), gl.Grid(*g), n)

    def test_best_grid_nonaspect(self):
        self.assertEqual(gl.best_grid(4, SCREEN, aspect=None), gl.Grid(2, 2))

    def test_assign_extra(self):
        pairs = gl.assign(list("abcdefg"), SCREEN, gl.Grid(3, 2))
        self.assertEqual(len(pairs), 6)

    def test_order(self):
        rects = {"tl": (0, 0, 10, 10), "tr": (900, 5, 10, 10), "bl": (0, 600, 10, 10)}
        self.assertEqual(gl.order_by_position(["bl", "tr", "tl"], rects.get), ["tl", "tr", "bl"])


if __name__ == "__main__":
    unittest.main()
