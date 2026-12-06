"""Win32 backend for App Resizer.

Everything here acts on other processes from the outside with documented
user32/dwmapi calls (the same family of calls PowerToys FancyZones uses).
No DLL injection, no hooks, no memory access to the target process.

How the minimum-size limit is bypassed
--------------------------------------
Windows enforces an app's minimum size like this: SetWindowPos sends
WM_WINDOWPOSCHANGING to the window, DefWindowProc answers it by asking the app
for WM_GETMINMAXINFO and clamps the size. Passing SWP_NOSENDCHANGING skips
WM_WINDOWPOSCHANGING entirely, so the clamp never runs. The app still gets
WM_WINDOWPOSCHANGED / WM_SIZE afterwards and *can* resize itself back; we
detect that and report it.

Windows with a caption also get the system minimum track size (about
136x39 px at 100% scale). Borderless mode removes the caption and sizing frame,
which removes that floor and gives the client area the full tile.
"""
import ctypes
import sys
import time
from ctypes import wintypes

if sys.platform != "win32":  # pragma: no cover
    raise ImportError("backend_windows only runs on Windows")

user32 = ctypes.WinDLL("user32", use_last_error=True)
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
try:
    dwmapi = ctypes.WinDLL("dwmapi")
except OSError:  # very old Windows
    dwmapi = None

# ---- constants -------------------------------------------------------------
GWL_STYLE, GWL_EXSTYLE = -16, -20
WS_CAPTION = 0x00C00000
WS_THICKFRAME = 0x00040000
WS_SYSMENU = 0x00080000
WS_MINIMIZEBOX = 0x00020000
WS_MAXIMIZEBOX = 0x00010000
WS_EX_TOOLWINDOW = 0x00000080
FRAME_BITS = WS_CAPTION | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX

SWP_NOSIZE, SWP_NOMOVE, SWP_NOZORDER = 0x1, 0x2, 0x4
SWP_NOACTIVATE, SWP_FRAMECHANGED = 0x10, 0x20
SWP_NOOWNERZORDER, SWP_NOSENDCHANGING = 0x200, 0x400
SWP_ASYNCWINDOWPOS = 0x4000
BASE_FLAGS = SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER

SW_RESTORE = 9
GW_OWNER = 4
DWMWA_EXTENDED_FRAME_BOUNDS = 9
DWMWA_CLOAKED = 14
PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
ERROR_ACCESS_DENIED = 5

# ---- signatures ------------------------------------------------------------
LONG_PTR = ctypes.c_ssize_t
if ctypes.sizeof(ctypes.c_void_p) == 8:
    _GetWindowLong = user32.GetWindowLongPtrW
    _SetWindowLong = user32.SetWindowLongPtrW
else:
    _GetWindowLong = user32.GetWindowLongW
    _SetWindowLong = user32.SetWindowLongW
_GetWindowLong.argtypes = [wintypes.HWND, ctypes.c_int]
_GetWindowLong.restype = LONG_PTR
_SetWindowLong.argtypes = [wintypes.HWND, ctypes.c_int, LONG_PTR]
_SetWindowLong.restype = LONG_PTR

user32.SetWindowPos.argtypes = [wintypes.HWND, wintypes.HWND, ctypes.c_int,
                                ctypes.c_int, ctypes.c_int, ctypes.c_int, wintypes.UINT]
user32.SetWindowPos.restype = wintypes.BOOL
user32.GetWindowRect.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.RECT)]
user32.IsWindow.argtypes = [wintypes.HWND]
user32.IsIconic.argtypes = [wintypes.HWND]
user32.IsZoomed.argtypes = [wintypes.HWND]
user32.IsHungAppWindow.argtypes = [wintypes.HWND]
user32.IsWindowVisible.argtypes = [wintypes.HWND]
user32.ShowWindow.argtypes = [wintypes.HWND, ctypes.c_int]
user32.GetWindow.argtypes = [wintypes.HWND, wintypes.UINT]
user32.GetWindow.restype = wintypes.HWND
user32.GetWindowTextLengthW.argtypes = [wintypes.HWND]
user32.GetWindowTextW.argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]
user32.GetClassNameW.argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]
user32.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
user32.WindowFromPoint.argtypes = [wintypes.POINT]
user32.WindowFromPoint.restype = wintypes.HWND
user32.GetAncestor.argtypes = [wintypes.HWND, wintypes.UINT]
user32.GetAncestor.restype = wintypes.HWND
kernel32.OpenProcess.restype = wintypes.HANDLE
kernel32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
kernel32.QueryFullProcessImageNameW.argtypes = [wintypes.HANDLE, wintypes.DWORD,
                                                wintypes.LPWSTR, ctypes.POINTER(wintypes.DWORD)]
kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
WNDENUMPROC = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)


# ---- DPI -------------------------------------------------------------------
def enable_dpi_awareness():
    """Work in real pixels, otherwise sizes are wrong on 125%/150% displays."""
    try:  # Windows 10 1703+: per-monitor v2
        if user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4)):
            return
    except AttributeError:
        pass
    try:  # Windows 8.1+
        ctypes.WinDLL("shcore").SetProcessDpiAwareness(2)
        return
    except (OSError, AttributeError):
        pass
    try:
        user32.SetProcessDPIAware()
    except AttributeError:
        pass


enable_dpi_awareness()


# ---- helpers ---------------------------------------------------------------
def _rect(hwnd):
    r = wintypes.RECT()
    if not user32.GetWindowRect(hwnd, ctypes.byref(r)):
        return None
    return (r.left, r.top, r.right - r.left, r.bottom - r.top)


def _frame_rect(hwnd):
    """Visible frame (without the invisible ~7px resize borders of Win10/11)."""
    if dwmapi is None:
        return None
    r = wintypes.RECT()
    hr = dwmapi.DwmGetWindowAttribute(wintypes.HWND(hwnd), DWMWA_EXTENDED_FRAME_BOUNDS,
                                      ctypes.byref(r), ctypes.sizeof(r))
    if hr != 0:
        return None
    return (r.left, r.top, r.right - r.left, r.bottom - r.top)


def _is_cloaked(hwnd):
    if dwmapi is None:
        return False
    v = ctypes.c_int(0)
    hr = dwmapi.DwmGetWindowAttribute(wintypes.HWND(hwnd), DWMWA_CLOAKED,
                                      ctypes.byref(v), ctypes.sizeof(v))
    return hr == 0 and v.value != 0


def _process_info(hwnd):
    pid = wintypes.DWORD()
    user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
    name = ""
    h = kernel32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, pid.value)
    if h:
        try:
            buf = ctypes.create_unicode_buffer(1024)
            size = wintypes.DWORD(len(buf))
            if kernel32.QueryFullProcessImageNameW(h, 0, buf, ctypes.byref(size)):
                name = buf.value.replace("/", "\\").rsplit("\\", 1)[-1]
        finally:
            kernel32.CloseHandle(h)
    return pid.value, name


def _text(fn, hwnd, n=512):
    buf = ctypes.create_unicode_buffer(n)
    fn(hwnd, buf, n)
    return buf.value


def window_info(hwnd):
    pid, proc = _process_info(hwnd)
    return {
        "hwnd": int(hwnd),
        "title": _text(user32.GetWindowTextW, hwnd),
        "class": _text(user32.GetClassNameW, hwnd, 256),
        "pid": pid,
        "process": proc,
        "rect": _rect(hwnd),
    }


# ---- public API ------------------------------------------------------------
def list_windows(process_name=None):
    """Top-level, visible, titled app windows (what Alt+Tab would show)."""
    want = process_name.lower() if process_name else None
    if want and not want.endswith(".exe"):
        want += ".exe"
    hwnds = []

    @WNDENUMPROC
    def cb(hwnd, _):
        if (user32.IsWindowVisible(hwnd)
                and user32.GetWindowTextLengthW(hwnd) > 0
                and not user32.GetWindow(hwnd, GW_OWNER)
                and not (_GetWindowLong(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW)
                and not _is_cloaked(hwnd)):
            hwnds.append(hwnd)
        return True

    user32.EnumWindows(cb, 0)
    out = []
    for h in hwnds:
        info = window_info(h)
        if want and info["process"].lower() != want:
            continue
        out.append(info)
    return out


def window_under_cursor():
    pt = wintypes.POINT()
    user32.GetCursorPos(ctypes.byref(pt))
    h = user32.WindowFromPoint(pt)
    return int(user32.GetAncestor(h, 2)) if h else None  # GA_ROOT


_saved_styles = {}


def set_borderless(hwnd, on=True):
    style = _GetWindowLong(hwnd, GWL_STYLE)
    if on:
        if not (style & FRAME_BITS):
            return True
        _saved_styles.setdefault(int(hwnd), style)
        new = style & ~FRAME_BITS
    else:
        new = _saved_styles.pop(int(hwnd), style | FRAME_BITS)
    ctypes.set_last_error(0)
    _SetWindowLong(hwnd, GWL_STYLE, new)
    ok = ctypes.get_last_error() == 0
    user32.SetWindowPos(hwnd, None, 0, 0, 0, 0,
                        BASE_FLAGS | SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED)
    return ok


def restore_style(hwnd):
    return set_borderless(hwnd, on=False)


def _close(a, b, tol=2):
    return a is not None and abs(a[2] - b[2]) <= tol and abs(a[3] - b[3]) <= tol


def force_resize(hwnd, x, y, w, h, borderless=False, visible_frame=True, settle_ms=120):
    """Move/resize any top-level window, ignoring the app's minimum size.

    x, y, w, h are physical pixels. With visible_frame=True the *visible* edges
    land on the rectangle (invisible Win10/11 borders are compensated), which
    is what you want when tiling. Returns (ok, actual_rect, note).
    """
    hwnd = int(hwnd)
    if not user32.IsWindow(hwnd):
        return False, None, "window no longer exists"
    if user32.IsIconic(hwnd) or user32.IsZoomed(hwnd):
        user32.ShowWindow(hwnd, SW_RESTORE)
    if borderless:
        set_borderless(hwnd, True)

    tx, ty, tw, th = x, y, max(1, w), max(1, h)
    if visible_frame:
        outer, frame = _rect(hwnd), _frame_rect(hwnd)
        if outer and frame:
            l = frame[0] - outer[0]
            t = frame[1] - outer[1]
            r = (outer[0] + outer[2]) - (frame[0] + frame[2])
            b = (outer[1] + outer[3]) - (frame[1] + frame[3])
            tx, ty, tw, th = x - l, y - t, tw + l + r, th + t + b
    target = (tx, ty, tw, th)

    flags = BASE_FLAGS
    if user32.IsHungAppWindow(hwnd):  # never block our UI on a frozen app
        flags |= SWP_ASYNCWINDOWPOS | SWP_NOSENDCHANGING
    note = ""
    # 1st try: the polite way. 2nd: skip WM_WINDOWPOSCHANGING (no min clamp).
    for extra in (0, SWP_NOSENDCHANGING):
        if not user32.SetWindowPos(hwnd, None, tx, ty, tw, th, flags | extra):
            if ctypes.get_last_error() == ERROR_ACCESS_DENIED:
                return False, _rect(hwnd), ("access denied: the target runs as admin, "
                                            "run App Resizer as admin too")
        if _close(_rect(hwnd), target):
            break
    else:
        note = "app or system clamped the size"

    if settle_ms:  # some apps snap back in their WM_SIZE handler
        time.sleep(settle_ms / 1000)
        if not _close(_rect(hwnd), target):
            note = note or "app resized itself back after the change"
    actual = _rect(hwnd)
    return _close(actual, target), actual, note
