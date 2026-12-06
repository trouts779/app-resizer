"""Linux X11 backend for App Resizer (ctypes + libX11, no extra packages).

On X11 the minimum size is only a hint (WM_NORMAL_HINTS) that the window
manager honours. We clear the min/max/increment hints, then ask the window
manager (or the X server directly when there is none) for the new geometry.
Wayland does not let one client move another's windows, so it is unsupported.
"""
import ctypes
import ctypes.util
import time
from ctypes import c_int, c_long, c_ulong, c_uint, c_char_p, c_void_p, POINTER, byref

_lib = ctypes.util.find_library("X11")
if not _lib:
    raise ImportError("libX11 not found")
x = ctypes.CDLL(_lib)

Window = Atom = c_ulong
x.XOpenDisplay.restype = c_void_p
x.XOpenDisplay.argtypes = [c_char_p]
x.XDefaultRootWindow.restype = Window
x.XDefaultRootWindow.argtypes = [c_void_p]
x.XInternAtom.restype = Atom
x.XInternAtom.argtypes = [c_void_p, c_char_p, c_int]
x.XGetWindowProperty.argtypes = [c_void_p, Window, Atom, c_long, c_long, c_int, Atom,
                                 POINTER(Atom), POINTER(c_int), POINTER(c_ulong),
                                 POINTER(c_ulong), POINTER(c_void_p)]
x.XFree.argtypes = [c_void_p]
x.XQueryTree.argtypes = [c_void_p, Window, POINTER(Window), POINTER(Window),
                         POINTER(POINTER(Window)), POINTER(c_uint)]
x.XGetGeometry.argtypes = [c_void_p, Window, POINTER(Window), POINTER(c_int), POINTER(c_int),
                           POINTER(c_uint), POINTER(c_uint), POINTER(c_uint), POINTER(c_uint)]
x.XTranslateCoordinates.argtypes = [c_void_p, Window, Window, c_int, c_int,
                                    POINTER(c_int), POINTER(c_int), POINTER(Window)]
x.XMoveResizeWindow.argtypes = [c_void_p, Window, c_int, c_int, c_uint, c_uint]
x.XSync.argtypes = [c_void_p, c_int]
x.XChangeProperty.argtypes = [c_void_p, Window, Atom, Atom, c_int, c_int, c_void_p, c_int]
x.XSendEvent.argtypes = [c_void_p, Window, c_int, c_long, c_void_p]
x.XQueryPointer.argtypes = [c_void_p, Window, POINTER(Window), POINTER(Window),
                            POINTER(c_int), POINTER(c_int), POINTER(c_int), POINTER(c_int),
                            POINTER(c_uint)]


class XSizeHints(ctypes.Structure):
    _fields_ = [("flags", c_long), ("x", c_int), ("y", c_int), ("width", c_int),
                ("height", c_int), ("min_width", c_int), ("min_height", c_int),
                ("max_width", c_int), ("max_height", c_int), ("width_inc", c_int),
                ("height_inc", c_int), ("min_aspect_x", c_int), ("min_aspect_y", c_int),
                ("max_aspect_x", c_int), ("max_aspect_y", c_int), ("base_width", c_int),
                ("base_height", c_int), ("win_gravity", c_int)]


x.XGetWMNormalHints.argtypes = [c_void_p, Window, POINTER(XSizeHints), POINTER(c_long)]
x.XSetWMNormalHints.argtypes = [c_void_p, Window, POINTER(XSizeHints)]

PMinSize, PMaxSize, PResizeInc, PAspect = 1 << 4, 1 << 5, 1 << 6, 1 << 7
XA_CARDINAL, XA_WINDOW, XA_STRING = 6, 33, 31

_dpy = x.XOpenDisplay(None)
if not _dpy:
    raise ImportError("cannot open X display")
_root = x.XDefaultRootWindow(_dpy)


def _atom(name):
    return x.XInternAtom(_dpy, name.encode(), 0)


def _prop(win, name, typ=0, fmt_items=False):
    actual, fmt, n, after, data = Atom(), c_int(), c_ulong(), c_ulong(), c_void_p()
    if x.XGetWindowProperty(_dpy, win, _atom(name), 0, 1 << 16, 0, typ, byref(actual),
                            byref(fmt), byref(n), byref(after), byref(data)) != 0 or not data:
        return None
    try:
        if fmt.value == 8:
            return ctypes.string_at(data, n.value).decode("utf-8", "replace")
        if fmt.value == 32:  # Xlib returns 32-bit items as C longs
            return list((c_ulong * n.value).from_address(data.value))
        return None
    finally:
        x.XFree(data)


def _rect(win):
    root, gx, gy, w, h, bw, d = Window(), c_int(), c_int(), c_uint(), c_uint(), c_uint(), c_uint()
    if not x.XGetGeometry(_dpy, win, byref(root), byref(gx), byref(gy),
                          byref(w), byref(h), byref(bw), byref(d)):
        return None
    ax, ay, child = c_int(), c_int(), Window()
    x.XTranslateCoordinates(_dpy, win, _root, 0, 0, byref(ax), byref(ay), byref(child))
    return (ax.value, ay.value, w.value, h.value)


def _wm_running():
    return bool(_prop(_root, "_NET_SUPPORTING_WM_CHECK", XA_WINDOW))


def _client_windows():
    lst = _prop(_root, "_NET_CLIENT_LIST", XA_WINDOW)
    if lst:
        return lst
    r, p, kids, n = Window(), Window(), POINTER(Window)(), c_uint()
    x.XQueryTree(_dpy, _root, byref(r), byref(p), byref(kids), byref(n))
    out = [kids[i] for i in range(n.value)]
    if kids:
        x.XFree(kids)
    return [w for w in out if _title(w)]


def _title(win):
    return _prop(win, "_NET_WM_NAME") or _prop(win, "WM_NAME") or ""


def _process(pid):
    try:
        with open(f"/proc/{pid}/comm") as f:
            return f.read().strip()
    except OSError:
        return ""


def window_info(win):
    pid = (_prop(win, "_NET_WM_PID", XA_CARDINAL) or [0])[0]
    return {"hwnd": int(win), "title": _title(win), "class": (_prop(win, "WM_CLASS") or "").split("\0")[0],
            "pid": pid, "process": _process(pid) if pid else "", "rect": _rect(win)}


def list_windows(process_name=None):
    want = process_name.lower() if process_name else None
    out = [window_info(w) for w in _client_windows()]
    if want:
        out = [i for i in out if want in (i["process"].lower(), i["class"].lower())]
    return out


def window_under_cursor():
    r, child = Window(), Window()
    a = [c_int() for _ in range(4)]
    m = c_uint()
    x.XQueryPointer(_dpy, _root, byref(r), byref(child), *[byref(v) for v in a], byref(m))
    return int(child.value) or None


def set_borderless(win, on=True):
    # _MOTIF_WM_HINTS: flags=2 (decorations), decorations=0 or 1
    hints = (c_long * 5)(2, 0, 0 if on else 1, 0, 0)
    a = _atom("_MOTIF_WM_HINTS")
    x.XChangeProperty(_dpy, win, a, a, 32, 0, hints, 5)
    x.XSync(_dpy, 0)
    return True


def restore_style(win):
    return set_borderless(win, on=False)


def _unlock_size_hints(win):
    hints, supplied = XSizeHints(), c_long()
    if x.XGetWMNormalHints(_dpy, win, byref(hints), byref(supplied)):
        hints.flags &= ~(PMinSize | PMaxSize | PResizeInc | PAspect)
        x.XSetWMNormalHints(_dpy, win, byref(hints))


class _ClientMessage(ctypes.Structure):
    _fields_ = [("type", c_int), ("serial", c_ulong), ("send_event", c_int), ("display", c_void_p),
                ("window", Window), ("message_type", Atom), ("format", c_int), ("l", c_long * 5)]


class _XEvent(ctypes.Union):
    _fields_ = [("xclient", _ClientMessage), ("pad", c_long * 24)]


def _net_moveresize(win, px, py, w, h):
    ev = _XEvent()
    ev.xclient.type = 33  # ClientMessage
    ev.xclient.window = win
    ev.xclient.message_type = _atom("_NET_MOVERESIZE_WINDOW")
    ev.xclient.format = 32
    # gravity NorthWest(1) | x,y,w,h present (bits 8-11) | source = pager (2 << 12)
    ev.xclient.l[:] = [1 | (0xF << 8) | (2 << 12), px, py, w, h]
    mask = (1 << 19) | (1 << 20)  # SubstructureNotify | SubstructureRedirect
    x.XSendEvent(_dpy, _root, 0, mask, byref(ev))


def _close(a, b, tol=2):
    return a is not None and abs(a[2] - b[2]) <= tol and abs(a[3] - b[3]) <= tol


def force_resize(win, px, py, w, h, borderless=False, visible_frame=True, settle_ms=120):
    win = int(win)
    if _rect(win) is None:
        return False, None, "window no longer exists"
    if borderless:
        set_borderless(win, True)
    w, h = max(1, w), max(1, h)
    _unlock_size_hints(win)
    if _wm_running():
        _net_moveresize(win, px, py, w, h)
    else:
        x.XMoveResizeWindow(_dpy, win, px, py, w, h)
    x.XSync(_dpy, 0)
    note = ""
    if settle_ms:
        time.sleep(settle_ms / 1000)
    actual = _rect(win)
    if not _close(actual, (px, py, w, h)):
        note = "window manager or app kept a different size"
    return _close(actual, (px, py, w, h)), actual, note
