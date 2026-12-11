# App Resizer

Resize any window to any size, even smaller than the app allows, and tile many windows into a grid with one click. Great for running several game clients (like Roblox) side by side on one screen.

![App Resizer](docs/screenshots/screenshot-dark.png)

## Download

1. Go to **[Releases](../../releases/latest)** and download **`AppResizer.exe`**.
2. Double-click it. No install needed.
3. If Windows says *"Windows protected your PC"*, click **More info**, then **Run anyway**.

App Resizer updates itself, so you only download it once.

## How to use

**Grid tab**
1. Pick the app (for Roblox: `RobloxPlayerBeta.exe`).
2. Hover over the squares to preview a layout, click to choose it, or press **Auto**.
3. Click **Tile this app** or press **Ctrl+Alt+T**.
4. To swap two windows, click a numbered spot in the preview, then another spot. You can also drag a tiled window by its title bar onto another one (hold Shift to just move it).

**Resize tab**
- Pick a window, type a size and click **Apply size**. It can go smaller than the app normally allows.
- Resized windows keep their size and place when you maximize and restore, minimize, or move them.
- Turn on **Unlock size limits when I drag a window's edge** to shrink any window by dragging its edge.

**Hotkeys:** Ctrl+Alt+T tile · Ctrl+Alt+P pick the window under the mouse · Ctrl+Alt+Up / Down grow or shrink it · Ctrl+Alt+S over one window, then over another, swaps them (works without title bars too)

**Settings** (top right): light or dark theme, accent colour, start with Windows, updates.

## Safe with games?

App Resizer only uses normal Windows window functions. It never injects code into a game or reads its memory.

## License

[MIT](LICENSE). Source code is in `src/`.
