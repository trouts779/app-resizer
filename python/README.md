# App Resizer: free resize core (v1)

Resize and move any app window to any size, including below the app's own
minimum, from the outside. The grid / tiling feature is built in its own
modules (`grid_layout.py`, `grid_tiler.py`) on top of this core.

## Files

| File | What it does |
|---|---|
| `resize_core.py` | One API for every OS, plus a small command line |
| `backend_windows.py` | Windows (main target): Win32 through `ctypes` |
| `backend_x11.py` | Linux on X11 (works; Wayland cannot support this) |
| `test_target.py` | A window that refuses to go below 800x600, to check the bypass |

API, the same on every OS:

```python
from resize_core import list_windows, force_resize, restore_style
for w in list_windows("RobloxPlayerBeta"):          # dicts: hwnd, title, pid, process, rect
    ok, rect, note = force_resize(w["hwnd"], 0, 0, 640, 360, borderless=True)
restore_style(hwnd)                                  # put the title bar back
```

Command line:

```
python resize_core.py list [process]
python resize_core.py resize <hwnd|process> WxH [X,Y] [--borderless]
python resize_core.py restore <hwnd|process>
```

## How to check it on your PC (Windows, Python 3.9+ from python.org)

1. `python test_target.py`, then try dragging it smaller: it stops at 800x600.
2. `python resize_core.py resize python 400x300 0,0`: it should go to 400x300.
3. With Roblox open: `python resize_core.py resize RobloxPlayerBeta 640x360 0,0 --borderless`

## How it gets below the minimum size

- Windows clamps a window's size when `SetWindowPos` sends it
  `WM_WINDOWPOSCHANGING`, which makes it ask the app for `WM_GETMINMAXINFO`.
  We first try a normal `SetWindowPos`; if the size was clamped, we retry with
  `SWP_NOSENDCHANGING`, which skips that message and so skips the clamp.
- A window with a title bar also has a system minimum (about 136x39 px).
  `--borderless` removes the title bar and sizing frame, which removes that
  floor and gives the game the whole tile.
- If an app resizes itself back afterwards (in its own `WM_SIZE` code), we
  report it in `note`. Beating that would need code injected into the app,
  which this tool deliberately does not do (see the anti-cheat section).
- The process is per-monitor DPI aware, so sizes are real pixels on 125% or
  150% displays, and the invisible 7 px Windows 10/11 borders are compensated
  so tiles touch edge to edge.

## Stack choice and tradeoffs

Python 3 + `ctypes`, no third-party packages, `tkinter` for the UI, packaged
later as a single `.exe` with PyInstaller.

- **Resources:** nothing runs in the background. Every call is one shot, so
  idle CPU is 0%. Memory is roughly 15 to 30 MB for Python + Tk (estimate,
  to measure on Windows). A C++ or C# build would be 2 to 10 MB, and is the
  upgrade path if that matters; the Win32 calls port over one to one.
- **Why not C# or C++ right now:** the build machine I work on cannot
  download the .NET SDK or a Windows compiler, so I could not build or test
  them. Python lets both threads share one codebase today.
- **Cross-platform:** Windows is complete. Linux X11 works (tested below).
  macOS would need the Accessibility API and the user's permission, and macOS
  apps can still refuse sizes below their own minimum, so it is planned, not
  built. Wayland does not let one app move another's windows at all.

## Roblox notes and anti-cheat risk

- Roblox on Windows uses the Hyperion (Byfron) anti-cheat. This tool only
  calls the same public window APIs that Windows itself, PowerToys
  FancyZones and every window manager use. It does not inject code, hook the
  game, or read its memory. **My guess: risk of a ban from resizing is very
  low**, but I cannot promise what Roblox's detection does.
- Things this tool will never do, because they are the ones anti-cheat flags:
  DLL injection, `SetWindowsHookEx` global hooks, or subclassing the game's
  window.
- Running several Roblox clients at once is a separate step (other tools do
  it by holding Roblox's single-instance lock). Roblox's position on this has
  changed over time, so check the current word before relying on it (I have
  not verified what these threads say today):
  [DevForum thread](https://devforum.roblox.com/t/running-multiple-official-roblox-clients-on-single-pc/3730867),
  [modified client policy](https://devforum.roblox.com/t/an-update-on-automated-action-against-modified-clients/3640609).
- **Guess, not tested:** I do not know Roblox's exact minimum window size. If
  the Roblox client snaps back after a shrink, `note` will say so; tell me
  and we look at other options.
- Six clients on 1920x1080 in a 3x2 grid is 640x540 per tile. Borderless
  gives the game all of it; with title bars you lose about 30 px each.

## What was tested

- Linux X11 backend: on a virtual display with two `xterm` windows,
  `resize xterm 320x180 10,10` gave exactly 320x180 (xterm normally only
  allows sizes in whole character cells). No window manager was running, so
  this does not prove the minimum-size bypass on Linux.
- Windows backend: compiles, but **not run yet**, because I have no Windows
  machine. Steps 1 to 3 above are the test.
