"""App Resizer core: one API, one backend per OS.

    from resize_core import list_windows, force_resize, restore_style
    ok, rect, note = force_resize(hwnd, x, y, w, h, borderless=False)

All functions are one-shot calls: nothing runs in the background, so the
tool uses no CPU while idle.

Backends:
  Windows  -> backend_windows.py (full support, the main target)
  Linux X11 -> backend_x11.py    (works; Wayland does not allow this at all)
  macOS    -> not yet (would need the Accessibility API; see README)

CLI (handy for testing):
  python resize_core.py list [process]
  python resize_core.py resize <hwnd|process> WxH [X,Y] [--borderless]
  python resize_core.py restore <hwnd|process>
"""
import os
import sys

if sys.platform == "win32":
    from backend_windows import (list_windows, force_resize, restore_style,  # noqa: F401
                                 set_borderless, window_under_cursor)
elif sys.platform.startswith("linux") and os.environ.get("DISPLAY"):
    from backend_x11 import (list_windows, force_resize, restore_style,  # noqa: F401
                             set_borderless, window_under_cursor)
else:
    def _unsupported(*_a, **_k):
        raise NotImplementedError(
            f"App Resizer has no backend for {sys.platform} yet "
            "(Linux needs an X11 session; macOS is planned).")
    list_windows = force_resize = restore_style = set_borderless = window_under_cursor = _unsupported


def _targets(arg):
    if arg.isdigit() or arg.lower().startswith("0x"):
        return [int(arg, 0)]
    return [w["hwnd"] for w in list_windows(arg)]


def main(argv):
    if not argv or argv[0] in ("-h", "--help"):
        print(__doc__)
        return 0
    cmd, rest = argv[0], argv[1:]
    if cmd == "list":
        for w in list_windows(rest[0] if rest else None):
            print(f"{w['hwnd']:>10}  {w['process'][:24]:<24} {str(w['rect']):<26} {w['title'][:60]}")
        return 0
    if cmd == "restore" and rest:
        for h in _targets(rest[0]):
            print(h, restore_style(h))
        return 0
    if cmd == "resize" and len(rest) >= 2:
        borderless = "--borderless" in rest
        args = [a for a in rest if not a.startswith("--")]
        w, h = (int(v) for v in args[1].lower().split("x"))
        x, y = (int(v) for v in args[2].split(",")) if len(args) > 2 else (None, None)
        hwnds = _targets(args[0])
        if not hwnds:
            print("no matching window")
            return 1
        for hwnd in hwnds:
            if x is None:
                info = [i for i in list_windows() if i["hwnd"] == hwnd]
                cx, cy = info[0]["rect"][:2] if info else (0, 0)
            else:
                cx, cy = x, y
            ok, rect, note = force_resize(hwnd, cx, cy, w, h, borderless=borderless)
            print(f"{hwnd}: ok={ok} rect={rect} {note}")
        return 0
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
