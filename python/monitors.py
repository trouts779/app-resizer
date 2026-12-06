"""Screen list for the grid feature: full bounds and work area (minus taskbar), in physical pixels.

Windows: real per-monitor info. Elsewhere: one screen, sized from Tk (good enough until
each OS backend grows its own monitor query).
"""
from __future__ import annotations

import sys
from dataclasses import dataclass


@dataclass
class Monitor:
    index: int
    bounds: tuple[int, int, int, int]  # x, y, w, h
    work: tuple[int, int, int, int]    # bounds minus taskbar/dock
    primary: bool

    def label(self) -> str:
        _, _, w, h = self.bounds
        return f"{self.index + 1}: {w}x{h}{' (main)' if self.primary else ''}"


def monitors(tk_root=None) -> list[Monitor]:
    if sys.platform == "win32":
        found = _win_monitors()
    else:
        found = []
    if not found:
        w, h = (tk_root.winfo_screenwidth(), tk_root.winfo_screenheight()) if tk_root else (1920, 1080)
        found = [Monitor(0, (0, 0, w, h), (0, 0, w, h), True)]
    found.sort(key=lambda m: (not m.primary, m.bounds[0], m.bounds[1]))
    for i, m in enumerate(found):
        m.index = i
    return found


def _win_monitors() -> list[Monitor]:
    import ctypes
    from ctypes import wintypes

    class MONITORINFO(ctypes.Structure):
        _fields_ = [("cbSize", wintypes.DWORD), ("rcMonitor", wintypes.RECT),
                    ("rcWork", wintypes.RECT), ("dwFlags", wintypes.DWORD)]

    user32 = ctypes.windll.user32
    proc_t = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HMONITOR, wintypes.HDC,
                                ctypes.POINTER(wintypes.RECT), wintypes.LPARAM)
    user32.EnumDisplayMonitors.argtypes = [wintypes.HDC, ctypes.c_void_p, proc_t, wintypes.LPARAM]
    user32.GetMonitorInfoW.argtypes = [wintypes.HMONITOR, ctypes.POINTER(MONITORINFO)]
    xywh = lambda r: (r.left, r.top, r.right - r.left, r.bottom - r.top)
    out: list[Monitor] = []

    def cb(hmon, _hdc, _rect, _lp):
        mi = MONITORINFO()
        mi.cbSize = ctypes.sizeof(mi)
        if user32.GetMonitorInfoW(hmon, ctypes.byref(mi)):
            out.append(Monitor(0, xywh(mi.rcMonitor), xywh(mi.rcWork), bool(mi.dwFlags & 1)))
        return True

    user32.EnumDisplayMonitors(None, None, proc_t(cb), 0)
    return out
