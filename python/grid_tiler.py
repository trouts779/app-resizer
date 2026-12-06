"""App Resizer: grid tiling window.

Pick an app (e.g. RobloxPlayerBeta.exe), pick a grid (or Auto), click Tile.
Hotkey Ctrl+Alt+T re-tiles with the current settings from anywhere.

Uses no CPU while idle: no polling or timers; the hotkey thread blocks in GetMessage.
Moving/resizing goes through resize_core (shared with the single-window resizer), so the
grid works on every OS that resize_core has a backend for. The hotkey is Windows-only for now.
"""
from __future__ import annotations

import ctypes
import json
import os
import sys
import threading
import tkinter as tk
from collections import Counter
from tkinter import ttk

import grid_layout as gl
import resize_core as rc
from monitors import Monitor, monitors

SETTINGS_PATH = os.path.join(os.environ.get("APPDATA", os.path.expanduser("~")), "AppResizer", "grid.json")
GRID_CHOICES = ["Auto", "2x1", "1x2", "2x2", "3x2", "2x3", "3x3", "4x2", "4x3", "4x4"]
DEFAULTS = {"app": "RobloxPlayerBeta.exe", "grid": "Auto", "monitor": 0, "gap": 0,
            "borderless": False, "use_taskbar_area": True, "keep_16_9": True}

MOD_ALT, MOD_CONTROL, MOD_NOREPEAT = 0x1, 0x2, 0x4000
WM_HOTKEY, WM_QUIT = 0x0312, 0x0012
HOTKEY_TILE = 1


def load_settings() -> dict:
    try:
        with open(SETTINGS_PATH, encoding="utf-8") as f:
            return {**DEFAULTS, **json.load(f)}
    except (OSError, ValueError):
        return dict(DEFAULTS)


def save_settings(s: dict) -> None:
    os.makedirs(os.path.dirname(SETTINGS_PATH), exist_ok=True)
    with open(SETTINGS_PATH, "w", encoding="utf-8") as f:
        json.dump(s, f, indent=2)


def find_windows(app: str | None, monitor: Monitor | None = None) -> list[dict]:
    """Windows of one app (any screen), or every app window centred on `monitor`."""
    own = os.getpid()
    wins = [w for w in rc.list_windows() if w["pid"] != own and w.get("rect")]
    if app:
        return [w for w in wins if w["process"].lower() == app.lower()]
    return [w for w in wins if _center_in(w["rect"], monitor.bounds)]


def tile(app: str | None, grid_text: str, monitor: Monitor, gap: int, borderless: bool,
         use_work_area: bool, keep_16_9: bool) -> str:
    """Tile windows of `app` (or all windows on `monitor` when app is None). Returns a status line."""
    area = monitor.work if use_work_area else monitor.bounds
    wins = find_windows(app, monitor)
    if not wins:
        return f"No windows found for {app or 'this screen'}."
    grid = (gl.best_grid(len(wins), area, aspect=16 / 9 if keep_16_9 else None)
            if grid_text.lower() == "auto" else gl.parse_grid(grid_text))
    wins = gl.order_by_position(wins, lambda w: w["rect"])
    failed: list[str] = []
    for win, (x, y, w, h) in gl.assign(wins, area, grid, gap):
        # settle_ms=0: no per-window wait, so tiling 6 windows is instant
        ok, _, note = rc.force_resize(win["hwnd"], x, y, w, h, borderless=borderless, settle_ms=0)
        if not ok:
            failed.append(note or "size refused")
    left_out = max(0, len(wins) - grid.cells)
    _, _, cw, ch = gl.cell_rects(area, grid, gap)[0]
    msg = f"Tiled {len(wins) - left_out} window(s) in {grid} ({cw}x{ch} each)."
    if failed:
        msg += f" {len(failed)} didn't fit their cell: {Counter(failed).most_common(1)[0][0]}."
    if left_out:
        msg += f" {left_out} didn't fit in the grid."
    return msg


def _center_in(rect, area) -> bool:
    x, y, w, h = rect
    ax, ay, aw, ah = area
    cx, cy = x + w / 2, y + h / 2
    return ax <= cx < ax + aw and ay <= cy < ay + ah


class HotkeyThread(threading.Thread):
    """Registers Ctrl+Alt+T and waits for it. Blocks in GetMessage, so it costs nothing while idle."""

    def __init__(self, on_hotkey):
        super().__init__(daemon=True)
        self.on_hotkey = on_hotkey
        self.thread_id = 0
        self.ok = False

    def run(self):
        if sys.platform != "win32":
            return
        from ctypes import wintypes
        user32 = ctypes.windll.user32
        self.thread_id = ctypes.windll.kernel32.GetCurrentThreadId()
        self.ok = bool(user32.RegisterHotKey(None, HOTKEY_TILE, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, ord("T")))
        msg = wintypes.MSG()
        while user32.GetMessageW(ctypes.byref(msg), None, 0, 0) > 0:
            if msg.message == WM_HOTKEY and msg.wParam == HOTKEY_TILE:
                self.on_hotkey()
        user32.UnregisterHotKey(None, HOTKEY_TILE)

    def stop(self):
        if self.thread_id:
            ctypes.windll.user32.PostThreadMessageW(self.thread_id, WM_QUIT, 0, 0)


class GridApp:
    def __init__(self, root: tk.Tk):
        self.root = root
        self.s = load_settings()
        root.title("App Resizer · Grid")
        root.resizable(False, False)
        f = ttk.Frame(root, padding=10)
        f.grid()

        ttk.Label(f, text="App").grid(row=0, column=0, sticky="w")
        self.app = tk.StringVar(value=self.s["app"])
        self.app_box = ttk.Combobox(f, textvariable=self.app, width=34)
        self.app_box.grid(row=0, column=1, columnspan=2, sticky="we", pady=2)
        ttk.Button(f, text="Refresh", command=self.refresh).grid(row=0, column=3, padx=(6, 0))

        ttk.Label(f, text="Grid").grid(row=1, column=0, sticky="w")
        self.grid_text = tk.StringVar(value=self.s["grid"])
        ttk.Combobox(f, textvariable=self.grid_text, values=GRID_CHOICES, width=8).grid(row=1, column=1, sticky="w", pady=2)
        ttk.Label(f, text="Gap px").grid(row=1, column=2, sticky="e")
        self.gap = tk.IntVar(value=self.s["gap"])
        ttk.Spinbox(f, from_=0, to=50, textvariable=self.gap, width=5).grid(row=1, column=3, sticky="w", padx=(6, 0))

        ttk.Label(f, text="Screen").grid(row=2, column=0, sticky="w")
        self.monitor = tk.StringVar()
        self.mon_box = ttk.Combobox(f, textvariable=self.monitor, state="readonly", width=20)
        self.mon_box.grid(row=2, column=1, columnspan=2, sticky="w", pady=2)

        self.borderless = tk.BooleanVar(value=self.s["borderless"])
        self.work = tk.BooleanVar(value=self.s["use_taskbar_area"])
        self.keep = tk.BooleanVar(value=self.s["keep_16_9"])
        ttk.Checkbutton(f, text="Hide title bars and borders (more room for each game)", variable=self.borderless).grid(row=3, column=0, columnspan=4, sticky="w")
        ttk.Checkbutton(f, text="Leave the taskbar visible", variable=self.work).grid(row=4, column=0, columnspan=4, sticky="w")
        ttk.Checkbutton(f, text="Auto grid favours 16:9 cells (games)", variable=self.keep).grid(row=5, column=0, columnspan=4, sticky="w")

        b = ttk.Frame(f)
        b.grid(row=6, column=0, columnspan=4, pady=(8, 4), sticky="we")
        ttk.Button(b, text="Tile this app" + ("  (Ctrl+Alt+T)" if sys.platform == "win32" else ""), command=self.tile_app).pack(side="left", expand=True, fill="x")
        ttk.Button(b, text="Tile everything on screen", command=self.tile_all).pack(side="left", expand=True, fill="x", padx=(6, 0))
        ttk.Button(b, text="Give borders back", command=self.restore_frames).pack(side="left", padx=(6, 0))

        self.status = tk.StringVar(value="Pick an app and a grid.")
        ttk.Label(f, textvariable=self.status, wraplength=420, foreground="#444").grid(row=7, column=0, columnspan=4, sticky="w")

        self.refresh()
        self.hotkey = HotkeyThread(lambda: root.after(0, self.tile_app))
        self.hotkey.start()
        root.protocol("WM_DELETE_WINDOW", self.close)

    def refresh(self):
        self.monitors = monitors(self.root)
        self.mon_box["values"] = [m.label() for m in self.monitors]
        self.mon_box.current(min(self.s["monitor"], len(self.monitors) - 1))
        counts = Counter(w["process"] for w in rc.list_windows() if w["pid"] != os.getpid())
        self.app_box["values"] = [exe for exe, _ in counts.most_common()]
        n = counts.get(self.app.get(), 0)
        self.status.set(f"{n} window(s) of {self.app.get()} open." if self.app.get() else "Pick an app.")

    def _settings(self) -> dict:
        self.s.update(app=self.app.get().strip(), grid=self.grid_text.get().strip() or "Auto",
                      monitor=self.mon_box.current(), gap=int(self.gap.get() or 0),
                      borderless=self.borderless.get(), use_taskbar_area=self.work.get(), keep_16_9=self.keep.get())
        save_settings(self.s)
        return self.s

    def _run(self, app):
        s = self._settings()
        try:
            msg = tile(app, s["grid"], self.monitors[s["monitor"]], s["gap"], s["borderless"],
                       s["use_taskbar_area"], s["keep_16_9"])
        except ValueError as e:
            msg = f"Can't use that grid: {e}"
        self.status.set(msg)

    def tile_app(self):
        self._run(self.app.get().strip() or None)

    def tile_all(self):
        self._run(None)

    def restore_frames(self):
        app = self.app.get().strip()
        wins = find_windows(app) if app else []
        for w in wins:
            rc.restore_style(w["hwnd"])
        self.status.set(f"Gave resize borders back to {len(wins)} window(s).")

    def close(self):
        self.hotkey.stop()
        self.root.destroy()


def main():
    root = tk.Tk()  # resize_core already made the process DPI aware on import
    GridApp(root)
    root.mainloop()


if __name__ == "__main__":
    main()
