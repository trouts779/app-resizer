# App Resizer: grid tiling (v1)

Snap windows into a grid such as 2x2, 3x2 or 3x3, or let it pick the grid for you.
Built for "6 Roblox clients on one 1920x1080 screen with no overlap", but it works with any app.

## Run it (Windows)
1. Install Python 3.10+ from python.org (tick "Add to PATH"). Nothing else to install.
2. Put these files in one folder: `grid_tiler.py`, `grid_layout.py`, `monitors.py`,
   `resize_core.py`, `backend_windows.py`.
3. Double-click `grid_tiler.py`, or run `pythonw grid_tiler.py` (no console window).

## Use it
- **App**: pick from the list of open apps, e.g. `RobloxPlayerBeta.exe`. Refresh after opening more.
- **Grid**: `Auto` picks the grid that makes each window biggest. Or type any `CxR`, e.g. `5x2`.
- **Tile this app** (or **Ctrl+Alt+T** from anywhere): every window of that app snaps to a cell.
- **Tile everything on screen**: all app windows on the chosen screen.
- **Hide title bars**: removes borders so each game gets the full cell. **Give borders back** undoes it.
- **Leave the taskbar visible**: tile inside the area above the taskbar.
- Settings are saved to `%APPDATA%\AppResizer\grid.json`.

What Auto picks on a 1920x1080 screen (taskbar visible, so 1920x1040):

| Windows | Grid | Each window |
|---|---|---|
| 2 | 2x1 | 960x1040 |
| 3 to 4 | 2x2 | 960x520 |
| 5 to 6 | 3x2 | 640x520 |
| 7 to 9 | 3x3 | 640x346 |

## Resource use
No background polling, timers or hooks. Idle, it is a sleeping Tk window plus one thread
blocked waiting for the hotkey: 0% CPU and roughly 15 to 25 MB of RAM. Work happens only when you click.

## Files
- `grid_layout.py`: pure grid math (cells, Auto pick, ordering). No OS calls. Tested by `test_grid_layout.py`.
- `monitors.py`: list of screens and their work areas (Windows; single-screen fallback elsewhere).
- `grid_tiler.py`: the control window, hotkey and the tile action. Moves windows through
  `resize_core.force_resize`, shared with the single-window resizer.

## Limits in v1
- Windows of an app running as administrator can't be moved unless App Resizer also runs as admin.
- Some apps snap back to their own minimum size; the status line says how many.
- Linux (X11) should work through resize_core's X11 backend, without the hotkey and with one screen. macOS not yet.
