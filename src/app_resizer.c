/* App Resizer for Windows (v2): one small native .exe, no install, no Python.
 *
 * - Grid: tile every window of one app (e.g. 6 Roblox clients) with a visual grid picker
 *   and a live preview of the screen.
 * - Resize one window to any size, even below the app's own minimum.
 * - Drag unlock: drag any window's edge past its minimum size.
 * - Light / dark / system theme, accent colours, Settings window.
 * - Auto-update from GitHub Releases (on launch or on request; never polls).
 *
 * Technique (same as the Python version): SetWindowPos from the outside, retried with
 * SWP_NOSENDCHANGING so Windows never asks the app for its minimum size (WM_GETMINMAXINFO).
 * Drag unlock listens for EVENT_SYSTEM_MOVESIZESTART/END with an *out-of-context*
 * SetWinEventHook (the accessibility API screen readers use: no DLL is loaded into any other
 * process) and, only while a drag is in progress, makes the window follow the mouse.
 * No DLL injection, no SetWindowsHookEx, no reading other processes' memory.
 *
 * Keep size: windows App Resizer sized keep that size and position when they are restored from
 * maximize/minimize or moved (Windows would clamp them back to the app's minimum). One
 * out-of-context WinEvent hook per process that owns such a window, so we only hear about
 * those windows; nothing runs while they sit still.
 *
 * Resources: no polling while idle. The only timer runs during a window drag when drag unlock
 * is on. Global keys use RegisterHotKey.
 *
 * Build: see build.sh (MinGW-w64).
 */
#define WIN32_LEAN_AND_MEAN
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <uxtheme.h>
#include <shlobj.h>
#include <shellapi.h>
#include <wchar.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <math.h>
#include <string.h>
#include <winhttp.h>
#include <bcrypt.h>
#include "version.h"

#define APP_TITLE L"App Resizer"
#define W_(x) L##x
#define WIDE(x) W_(x)
#define APP_VERSION WIDE(APP_VERSION_A)
#define GH_REPO L"trouts779/app-resizer"
#define UPDATE_API L"https://api.github.com/repos/" GH_REPO L"/releases/latest"
#define RELEASES_PAGE L"https://github.com/" GH_REPO L"/releases"
#define MAX_WINS 512
#define TIMES L"\x00D7"
#define DOT L"\x00B7"
#define RUN_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"

/* ------------------------------------------------------------------ ids */
enum {
    ID_NONE = 0,
    ID_NAV_GRID = 100, ID_NAV_RESIZE, ID_SETTINGS_BTN,
    ID_APP = 110, ID_APP_REFRESH, ID_SCREEN, ID_GAP, ID_PICKER, ID_PREVIEW, ID_AUTO,
    ID_BORDERLESS, ID_TASKBAR, ID_169, ID_TILE_APP, ID_TILE_ALL, ID_BORDERS_BACK, ID_SWAP,
    ID_SZ_FIT, ID_SZ_SMALL, ID_SZ_SMALLER, ID_SZ_CUSTOM, ID_CW, ID_CH,
    ID_WIN = 130, ID_WIN_REFRESH, ID_W, ID_H, ID_X, ID_Y, ID_READ, ID_ONE_BORDERLESS,
    ID_APPLY, ID_ONE_BORDER_BACK, ID_DRAG_UNLOCK,
    ID_TH_SYS = 150, ID_TH_LIGHT, ID_TH_DARK, ID_ACC0, ID_ACC1, ID_ACC2, ID_ACC3, ID_ACC4, ID_ACC5,
    ID_TOPMOST = 160, ID_STARTUP, ID_HOTKEYS, ID_OPEN_FOLDER, ID_DONE,
    ID_UPD_AUTO = 170, ID_UPD_CHECK, ID_UPD_PAGE,
    ID_CLOSE_MIN = 180, ID_CLOSE_EXIT, ID_QUIT
};
enum { HK_TILE = 1, HK_PICK, HK_SHRINK, HK_GROW, HK_SWAP };
enum { TIMER_DRAG = 1, TIMER_DRAG_FINAL, TIMER_KEEP_MOVE, TIMER_SWAP_PICK };
#define WM_APP_SETGRID (WM_APP + 1)   /* wParam cols, lParam rows (0 = Auto); used by tests */
#define WM_APP_UPDATE (WM_APP + 2)    /* lParam: UpdateInfo* from the check thread */
#define WM_APP_DOWNLOADED (WM_APP + 3) /* lParam: UpdateInfo* from the download thread */
#define WM_APP_TRAY (WM_APP + 4)       /* notification-area icon events */
enum { TRAY_OPEN = 1, TRAY_EXIT };

/* control kinds */
enum { K_CARD, K_HEADER, K_TITLE, K_TEXT, K_SUB, K_DYN, K_DYNSUB, K_STATUS, K_TRACK, K_KEYS,
       K_EDIT, K_COMBO, K_COMBO_EDIT, K_BTN, K_PRIMARY, K_SEG, K_TAB, K_GHOST, K_TOGGLE, K_SWATCH,
       K_PICKER, K_PREVIEW };
#define PICK_CELL 18   /* grid picker cell and gap, 96-dpi px */
#define PICK_GAP 3
enum { P_ALL = 0, P_GRID = 1, P_RESIZE = 2 };

/* ------------------------------------------------------------------ types */
typedef struct { int x, y, w, h; } Rc;
typedef struct { HWND hwnd; DWORD pid; wchar_t title[256]; wchar_t proc[MAX_PATH]; Rc rect; } WinInfo;
typedef struct { Rc bounds, work; BOOL primary; } Mon;

typedef struct {
    int id, kind, win, page, oncard;
    const wchar_t *text;
    int x, y, w, h;
    HWND hwnd;
    int state, hover;
} Ctl;

typedef struct {
    COLORREF bg, card, border, text, sub, btn, btnHover, btnDown, btnLine, edit, editBorder,
             toggleOff, desk, taskbar, cellEmpty, cellLine, track, tabSel, chip, accent, accentHover, accentText;
} Theme;

/* ------------------------------------------------------------------ state */
static HINSTANCE g_inst;
static HWND g_main, g_settings;
static HFONT g_font, g_font_bold, g_font_title, g_font_small, g_font_icon;
static int g_font_h = 16;
static UINT g_dpi = 96;
static Theme T;
static HBRUSH g_br_bg, g_br_card, g_br_edit;
static BOOL g_dark;
static int g_theme;          /* 0 system, 1 light, 2 dark */
static int g_accent;         /* index into ACCENTS */
static int g_page = P_GRID;
static BOOL g_hotkeys = TRUE, g_topmost = FALSE;
static BOOL g_close_min = TRUE;   /* the close button hides App Resizer to its notification-area icon instead of exiting */
static BOOL g_tray_on;            /* the notification-area icon is showing */
static UINT g_msg_taskbar_created;
static BOOL g_quitting;           /* a real exit was asked for (Exit button, update, taskbar close while minimised) */

static WinInfo g_wins[MAX_WINS]; static int g_nwins;   /* "one window" list */
static WinInfo g_tmp[MAX_WINS];                        /* scratch */
static WinInfo g_cache[MAX_WINS]; static int g_ncache; /* last enumeration, for counting */
static Mon g_mons[16]; static int g_nmons;
static wchar_t g_ini[MAX_PATH];

static BOOL g_auto = TRUE;
static int g_cols = 3, g_rows = 2;     /* chosen grid when not Auto */
static int g_hc, g_hr;                 /* hovered picker cell (1-based), 0 = none */
static int g_pc = 3, g_pr = 2;         /* grid the preview shows */
static int g_app_count;
static HWND g_cell_h[64];               /* the app's window sitting in each preview cell, if any */
static BOOL g_any_placed;               /* at least one app window sits in a cell */
static int g_swap_sel = -1;             /* preview cell picked for a swap, -1 = none */
enum { SZ_FIT, SZ_SMALL, SZ_SMALLER, SZ_CUSTOM };
static int g_size = SZ_FIT;             /* window size inside the grid */
static int g_cw, g_ch;                  /* custom window size (0 = full cell) */
static BOOL g_size_capped;              /* custom size was bigger than a cell */
static BOOL g_filling;                  /* we are writing the size boxes ourselves */

static wchar_t g_status[512] = L"Ready.";
static wchar_t g_pick_label[64] = L"Auto";
static wchar_t g_caption[256] = L"";
static wchar_t g_upd_title[64] = L"Updates";
static wchar_t g_upd_status[160] = L"";
static BOOL g_updating, g_relaunch;
static wchar_t g_exe[MAX_PATH];

typedef struct { HWND hwnd; LONG_PTR style; } SavedStyle;
static SavedStyle g_saved[256]; static int g_nsaved;

typedef HRESULT (WINAPI *DwmGetWindowAttribute_t)(HWND, DWORD, PVOID, DWORD);
typedef HRESULT (WINAPI *DwmSetWindowAttribute_t)(HWND, DWORD, LPCVOID, DWORD);
typedef UINT (WINAPI *GetDpiForWindow_t)(HWND);
static DwmGetWindowAttribute_t pDwmGetWindowAttribute;
static DwmSetWindowAttribute_t pDwmSetWindowAttribute;
static GetDpiForWindow_t pGetDpiForWindow;

/* drag unlock */
static HWINEVENTHOOK g_hook;
static struct { HWND h; RECT r0, last; POINT p0; int ht; BOOL active, have_last, forced; } g_drag;
static void keep_track(HWND h);
static void hint_show(HWND below, const RECT *r, const wchar_t *label);
static void hint_hide(void);
static void swap_pick_cancel(void);
static void swap_cancel_sel(void);
static BOOL center_in(Rc r, Rc a);
static void do_swap_hotkey(void);

static const COLORREF ACCENTS[6] = {
    RGB(0x2F, 0x7B, 0xEA), RGB(0x8B, 0x5C, 0xF6), RGB(0x1F, 0x9D, 0x68),
    RGB(0xEE, 0x84, 0x14), RGB(0xE5, 0x48, 0x7D), RGB(0xE0, 0x43, 0x43)
};

#define FRAME_BITS (WS_CAPTION | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX)
#define BASE_FLAGS (SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER)

/* ------------------------------------------------------------------ layout table */
static Ctl g_ctl[] = {
    /* main window, header */
    { ID_NONE, K_HEADER, 0, P_ALL, 0, APP_TITLE, 20, 14, 200, 32 },
    { ID_NONE, K_TRACK, 0, P_ALL, 0, NULL, 272, 14, 164, 32 },
    { ID_NAV_GRID, K_TAB, 0, P_ALL, 0, L"Grid", 275, 17, 78, 26 },
    { ID_NAV_RESIZE, K_TAB, 0, P_ALL, 0, L"Resize", 355, 17, 78, 26 },
    { ID_SETTINGS_BTN, K_GHOST, 0, P_ALL, 0, L"\xE713\tSettings", 444, 14, 100, 32 },

    /* grid page: which windows */
    { ID_NONE, K_CARD, 0, P_GRID, 0, NULL, 16, 60, 528, 126 },
    { ID_NONE, K_TITLE, 0, P_GRID, 1, L"Windows to tile", 32, 72, 300, 20 },
    { ID_NONE, K_TEXT, 0, P_GRID, 1, L"App", 32, 102, 60, 32 },
    { ID_APP, K_COMBO_EDIT, 0, P_GRID, 1, NULL, 96, 102, 340, 300 },
    { ID_APP_REFRESH, K_BTN, 0, P_GRID, 1, L"Refresh", 444, 102, 84, 32 },
    { ID_NONE, K_TEXT, 0, P_GRID, 1, L"Screen", 32, 142, 60, 32 },
    { ID_SCREEN, K_COMBO, 0, P_GRID, 1, NULL, 96, 142, 228, 200 },
    { ID_NONE, K_TEXT, 0, P_GRID, 1, L"Gap", 340, 142, 34, 32 },
    { ID_GAP, K_EDIT, 0, P_GRID, 1, NULL, 376, 142, 60, 32 },
    { ID_NONE, K_TEXT, 0, P_GRID, 1, L"px", 444, 142, 30, 32 },

    /* grid page: layout */
    { ID_NONE, K_CARD, 0, P_GRID, 0, NULL, 16, 198, 528, 278 },
    { ID_NONE, K_TITLE, 0, P_GRID, 1, L"Grid", 32, 210, 60, 20 },
    { ID_NONE, K_DYN, 0, P_GRID, 1, g_pick_label, 216, 210, 312, 20 },
    { ID_PICKER, K_PICKER, 0, P_GRID, 1, NULL, 32, 240, 8 * PICK_CELL + 7 * PICK_GAP, 6 * PICK_CELL + 5 * PICK_GAP },
    { ID_AUTO, K_SEG, 0, P_GRID, 1, L"Auto", 32, 376, 70, 28 },
    { ID_NONE, K_SUB, 0, P_GRID, 1, L"or pick a size above", 108, 382, 100, 20 },
    { ID_PREVIEW, K_PREVIEW, 0, P_GRID, 1, NULL, 216, 240, 312, 140 },
    { ID_NONE, K_DYNSUB, 0, P_GRID, 1, g_caption, 216, 386, 312, 34 },
    { ID_NONE, K_TEXT, 0, P_GRID, 1, L"Size", 32, 430, 60, 32 },
    { ID_NONE, K_TRACK, 0, P_GRID, 1, NULL, 96, 430, 288, 32 },
    { ID_SZ_FIT, K_TAB, 0, P_GRID, 1, L"Fit screen", 99, 433, 80, 26 },
    { ID_SZ_SMALL, K_TAB, 0, P_GRID, 1, L"Small", 179, 433, 62, 26 },
    { ID_SZ_SMALLER, K_TAB, 0, P_GRID, 1, L"Smaller", 241, 433, 70, 26 },
    { ID_SZ_CUSTOM, K_TAB, 0, P_GRID, 1, L"Custom", 311, 433, 70, 26 },
    { ID_CW, K_EDIT, 0, P_GRID, 1, NULL, 394, 430, 60, 32 },
    { ID_NONE, K_TEXT, 0, P_GRID, 1, TIMES, 457, 430, 10, 32 },
    { ID_CH, K_EDIT, 0, P_GRID, 1, NULL, 468, 430, 60, 32 },

    /* grid page: options */
    { ID_NONE, K_CARD, 0, P_GRID, 0, NULL, 16, 488, 528, 76 },
    { ID_BORDERLESS, K_TOGGLE, 0, P_GRID, 1, L"Hide title bars", 32, 498, 240, 28 },
    { ID_TASKBAR, K_TOGGLE, 0, P_GRID, 1, L"Keep the taskbar visible", 288, 498, 240, 28 },
    { ID_169, K_TOGGLE, 0, P_GRID, 1, L"Auto prefers 16:9 (games)", 32, 528, 240, 28 },
    { ID_SWAP, K_TOGGLE, 0, P_GRID, 1, L"Drop on a window to swap", 288, 528, 240, 28 },

    { ID_TILE_APP, K_PRIMARY, 0, P_GRID, 0, L"Tile this app\tCtrl+Alt+T", 16, 578, 228, 36 },
    { ID_TILE_ALL, K_BTN, 0, P_GRID, 0, L"Tile all on screen", 252, 578, 150, 36 },
    { ID_BORDERS_BACK, K_BTN, 0, P_GRID, 0, L"Borders back", 410, 578, 134, 36 },

    /* resize page */
    { ID_NONE, K_CARD, 0, P_RESIZE, 0, NULL, 16, 60, 528, 246 },
    { ID_NONE, K_TITLE, 0, P_RESIZE, 1, L"Resize one window", 32, 72, 300, 20 },
    { ID_NONE, K_TEXT, 0, P_RESIZE, 1, L"Window", 32, 102, 60, 32 },
    { ID_WIN, K_COMBO, 0, P_RESIZE, 1, NULL, 96, 102, 340, 300 },
    { ID_WIN_REFRESH, K_BTN, 0, P_RESIZE, 1, L"Refresh", 444, 102, 84, 32 },
    { ID_NONE, K_TEXT, 0, P_RESIZE, 1, L"Width", 32, 142, 60, 32 },
    { ID_W, K_EDIT, 0, P_RESIZE, 1, NULL, 96, 142, 80, 32 },
    { ID_NONE, K_TEXT, 0, P_RESIZE, 1, L"Height", 194, 142, 50, 32 },
    { ID_H, K_EDIT, 0, P_RESIZE, 1, NULL, 248, 142, 80, 32 },
    { ID_READ, K_BTN, 0, P_RESIZE, 1, L"Use current", 418, 142, 110, 32 },
    { ID_NONE, K_TEXT, 0, P_RESIZE, 1, L"X", 32, 182, 60, 32 },
    { ID_X, K_EDIT, 0, P_RESIZE, 1, NULL, 96, 182, 80, 32 },
    { ID_NONE, K_TEXT, 0, P_RESIZE, 1, L"Y", 194, 182, 50, 32 },
    { ID_Y, K_EDIT, 0, P_RESIZE, 1, NULL, 248, 182, 80, 32 },
    { ID_ONE_BORDERLESS, K_TOGGLE, 0, P_RESIZE, 1, L"Hide its title bar and borders", 32, 222, 400, 28 },
    { ID_APPLY, K_PRIMARY, 0, P_RESIZE, 1, L"Apply size", 32, 258, 120, 32 },
    { ID_ONE_BORDER_BACK, K_BTN, 0, P_RESIZE, 1, L"Borders back", 160, 258, 120, 32 },

    { ID_NONE, K_CARD, 0, P_RESIZE, 0, NULL, 16, 318, 528, 136 },
    { ID_NONE, K_TITLE, 0, P_RESIZE, 1, L"Drag past the size limit", 32, 330, 400, 20 },
    { ID_DRAG_UNLOCK, K_TOGGLE, 0, P_RESIZE, 1, L"Unlock size limits when I drag a window's edge", 32, 356, 496, 28 },
    { ID_NONE, K_SUB, 0, P_RESIZE, 1,
      L"Drag the edge of any window and it keeps following your mouse below the app's own minimum size. "
      L"App Resizer only listens for the start and end of a drag (the same signal screen readers use). "
      L"Nothing is injected into the app.", 32, 390, 496, 50 },

    { ID_NONE, K_CARD, 0, P_RESIZE, 0, NULL, 16, 466, 528, 148 },
    { ID_NONE, K_TITLE, 0, P_RESIZE, 1, L"Hotkeys (work from any app)", 32, 478, 400, 20 },
    { ID_NONE, K_KEYS, 0, P_RESIZE, 1,
      L"Ctrl+Alt+T\tTile the chosen app\n"
      L"Ctrl+Alt+P\tPick the window under the mouse\n"
      L"Ctrl+Alt+Up / Down\tGrow or shrink it by 10%\n"
      L"Ctrl+Alt+S\tOver one window, then another: swap them", 32, 504, 496, 104 },

    { ID_NONE, K_STATUS, 0, P_ALL, 0, g_status, 0, 628, 560, 36 },

    /* settings window */
    { ID_NONE, K_HEADER, 1, P_ALL, 0, L"Settings", 20, 14, 200, 32 },
    { ID_NONE, K_CARD, 1, P_ALL, 0, NULL, 16, 60, 368, 126 },
    { ID_NONE, K_TITLE, 1, P_ALL, 1, L"Appearance", 32, 72, 200, 20 },
    { ID_NONE, K_TEXT, 1, P_ALL, 1, L"Theme", 32, 100, 80, 32 },
    { ID_NONE, K_TRACK, 1, P_ALL, 1, NULL, 112, 100, 256, 32 },
    { ID_TH_SYS, K_TAB, 1, P_ALL, 1, L"System", 115, 103, 84, 26 },
    { ID_TH_LIGHT, K_TAB, 1, P_ALL, 1, L"Light", 199, 103, 84, 26 },
    { ID_TH_DARK, K_TAB, 1, P_ALL, 1, L"Dark", 283, 103, 82, 26 },
    { ID_NONE, K_TEXT, 1, P_ALL, 1, L"Accent", 32, 142, 80, 32 },
    { ID_ACC0, K_SWATCH, 1, P_ALL, 1, L"Blue", 110, 143, 30, 30 },
    { ID_ACC1, K_SWATCH, 1, P_ALL, 1, L"Purple", 146, 143, 30, 30 },
    { ID_ACC2, K_SWATCH, 1, P_ALL, 1, L"Green", 182, 143, 30, 30 },
    { ID_ACC3, K_SWATCH, 1, P_ALL, 1, L"Orange", 218, 143, 30, 30 },
    { ID_ACC4, K_SWATCH, 1, P_ALL, 1, L"Pink", 254, 143, 30, 30 },
    { ID_ACC5, K_SWATCH, 1, P_ALL, 1, L"Red", 290, 143, 30, 30 },
    { ID_NONE, K_CARD, 1, P_ALL, 0, NULL, 16, 198, 368, 172 },
    { ID_NONE, K_TITLE, 1, P_ALL, 1, L"Behaviour", 32, 210, 200, 20 },
    { ID_TOPMOST, K_TOGGLE, 1, P_ALL, 1, L"Keep App Resizer on top", 32, 236, 336, 28 },
    { ID_STARTUP, K_TOGGLE, 1, P_ALL, 1, L"Start with Windows (minimised)", 32, 264, 336, 28 },
    { ID_HOTKEYS, K_TOGGLE, 1, P_ALL, 1, L"Global hotkeys (Ctrl+Alt+T, P, S, Up, Down)", 32, 292, 336, 28 },
    { ID_NONE, K_TEXT, 1, P_ALL, 1, L"Close button", 32, 326, 90, 32 },
    { ID_NONE, K_TRACK, 1, P_ALL, 1, NULL, 128, 326, 240, 32 },
    { ID_CLOSE_MIN, K_TAB, 1, P_ALL, 1, L"Hide to tray icon", 131, 329, 150, 26 },
    { ID_CLOSE_EXIT, K_TAB, 1, P_ALL, 1, L"Exit", 281, 329, 84, 26 },
    { ID_NONE, K_CARD, 1, P_ALL, 0, NULL, 16, 382, 368, 140 },
    { ID_NONE, K_TITLE, 1, P_ALL, 1, g_upd_title, 32, 394, 336, 20 },
    { ID_UPD_AUTO, K_TOGGLE, 1, P_ALL, 1, L"Check for updates when App Resizer starts", 32, 420, 336, 28 },
    { ID_UPD_CHECK, K_BTN, 1, P_ALL, 1, L"Check now", 32, 456, 104, 32 },
    { ID_UPD_PAGE, K_BTN, 1, P_ALL, 1, L"Release notes", 144, 456, 120, 32 },
    { ID_NONE, K_SUB, 1, P_ALL, 1, g_upd_status, 32, 494, 336, 20 },
    { ID_OPEN_FOLDER, K_GHOST, 1, P_ALL, 0, L"\xE8B7\tSettings folder", 16, 536, 150, 36 },
    { ID_QUIT, K_GHOST, 1, P_ALL, 0, L"\xE7E8\tExit app", 168, 536, 108, 36 },
    { ID_DONE, K_PRIMARY, 1, P_ALL, 0, L"Done", 284, 536, 100, 36 },
};
#define NCTL (int)(sizeof g_ctl / sizeof g_ctl[0])
static const int CLIENT_W[2] = { 560, 400 };
static const int CLIENT_H[2] = { 664, 588 };

/* ================================================================== helpers */
static int S(int v) { return MulDiv(v, (int)g_dpi, 96); }

static Ctl *find_id(int id)
{
    for (int i = 0; i < NCTL; i++) if (g_ctl[i].id == id) return &g_ctl[i];
    return NULL;
}
static Ctl *find_hwnd(HWND h)
{
    for (int i = 0; i < NCTL; i++) if (g_ctl[i].hwnd == h && h) return &g_ctl[i];
    return NULL;
}
static HWND ctl(int id) { Ctl *c = find_id(id); return c ? c->hwnd : NULL; }
static RECT srect(const Ctl *c) { RECT r = { S(c->x), S(c->y), S(c->x + c->w), S(c->y + c->h) }; return r; }
static HWND win_of(const Ctl *c) { return c->win ? g_settings : g_main; }
static BOOL visible(const Ctl *c) { return c->win == 1 || c->page == P_ALL || c->page == g_page; }

static int state(int id) { Ctl *c = find_id(id); return c ? c->state : 0; }
static void set_state(int id, int v)
{
    Ctl *c = find_id(id);
    if (!c) return;
    c->state = v;
    if (c->hwnd) InvalidateRect(c->hwnd, NULL, FALSE);
}
static BOOL checked(int id) { return state(id) != 0; }

static void invalidate_ctl(int id)
{
    Ctl *c = find_id(id);
    if (!c) return;
    HWND w = win_of(c);
    if (!w) return;
    RECT r = srect(c);
    InflateRect(&r, S(2), S(2));
    InvalidateRect(w, &r, FALSE);
}

static COLORREF mix(COLORREF a, COLORREF b, double t)
{
    return RGB((int)(GetRValue(a) * (1 - t) + GetRValue(b) * t),
               (int)(GetGValue(a) * (1 - t) + GetGValue(b) * t),
               (int)(GetBValue(a) * (1 - t) + GetBValue(b) * t));
}

static void enable_dpi_awareness(void)
{
    HMODULE u = GetModuleHandleW(L"user32.dll");
    typedef BOOL (WINAPI *Ctx_t)(HANDLE);
    Ctx_t ctx = (Ctx_t)GetProcAddress(u, "SetProcessDpiAwarenessContext");
    if (ctx && ctx((HANDLE)(INT_PTR)-4)) return;
    HMODULE sh = LoadLibraryW(L"shcore.dll");
    if (sh) {
        typedef HRESULT (WINAPI *Aw_t)(int);
        Aw_t aw = (Aw_t)GetProcAddress(sh, "SetProcessDpiAwareness");
        if (aw && aw(2) == S_OK) return;
    }
    typedef BOOL (WINAPI *Old_t)(void);
    Old_t old = (Old_t)GetProcAddress(u, "SetProcessDPIAware");
    if (old) old();
}

/* ================================================================== window queries */
static BOOL get_rect(HWND h, Rc *out)
{
    RECT r;
    if (!GetWindowRect(h, &r)) return FALSE;
    *out = (Rc){ r.left, r.top, r.right - r.left, r.bottom - r.top };
    return TRUE;
}
static BOOL get_frame_rect(HWND h, Rc *out)
{
    RECT r;
    if (!pDwmGetWindowAttribute) return FALSE;
    if (pDwmGetWindowAttribute(h, 9 /*DWMWA_EXTENDED_FRAME_BOUNDS*/, &r, sizeof r) != S_OK) return FALSE;
    *out = (Rc){ r.left, r.top, r.right - r.left, r.bottom - r.top };
    return TRUE;
}
static BOOL is_cloaked(HWND h)
{
    int v = 0;
    if (!pDwmGetWindowAttribute) return FALSE;
    return pDwmGetWindowAttribute(h, 14 /*DWMWA_CLOAKED*/, &v, sizeof v) == S_OK && v != 0;
}
static void process_name(DWORD pid, wchar_t *out, DWORD cap)
{
    out[0] = 0;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return;
    wchar_t buf[MAX_PATH * 2];
    DWORD n = MAX_PATH * 2;
    if (QueryFullProcessImageNameW(p, 0, buf, &n)) {
        wchar_t *s = wcsrchr(buf, L'\\');
        lstrcpynW(out, s ? s + 1 : buf, (int)cap);
    }
    CloseHandle(p);
}

typedef struct { WinInfo *arr; int n, cap; } WinList;
static BOOL CALLBACK enum_cb(HWND h, LPARAM lp)
{
    WinList *L = (WinList *)lp;
    if (L->n >= L->cap) return FALSE;
    if (!IsWindowVisible(h) || GetWindowTextLengthW(h) == 0) return TRUE;
    if (GetWindow(h, GW_OWNER)) return TRUE;
    if (GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return TRUE;
    if (is_cloaked(h)) return TRUE;
    WinInfo *w = &L->arr[L->n];
    w->hwnd = h;
    GetWindowThreadProcessId(h, &w->pid);
    if (w->pid == GetCurrentProcessId()) return TRUE;
    GetWindowTextW(h, w->title, 256);
    process_name(w->pid, w->proc, MAX_PATH);
    if (!get_rect(h, &w->rect)) return TRUE;
    L->n++;
    return TRUE;
}
static int list_windows(WinInfo *arr, int cap)
{
    WinList L = { arr, 0, cap };
    EnumWindows(enum_cb, (LPARAM)&L);
    return L.n;
}

static BOOL CALLBACK mon_cb(HMONITOR hm, HDC dc, LPRECT r, LPARAM lp)
{
    (void)dc; (void)r; (void)lp;
    if (g_nmons >= 16) return FALSE;
    MONITORINFO mi = { sizeof mi };
    if (GetMonitorInfoW(hm, &mi)) {
        Mon *m = &g_mons[g_nmons++];
        m->bounds = (Rc){ mi.rcMonitor.left, mi.rcMonitor.top,
                          mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top };
        m->work = (Rc){ mi.rcWork.left, mi.rcWork.top,
                        mi.rcWork.right - mi.rcWork.left, mi.rcWork.bottom - mi.rcWork.top };
        m->primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
    }
    return TRUE;
}
static int mon_cmp(const void *a, const void *b)
{
    const Mon *x = a, *y = b;
    if (x->primary != y->primary) return x->primary ? -1 : 1;
    if (x->bounds.x != y->bounds.x) return x->bounds.x - y->bounds.x;
    return x->bounds.y - y->bounds.y;
}
static void load_monitors(void)
{
    g_nmons = 0;
    EnumDisplayMonitors(NULL, NULL, mon_cb, 0);
    if (g_nmons == 0) {
        int w = GetSystemMetrics(SM_CXSCREEN), h = GetSystemMetrics(SM_CYSCREEN);
        g_mons[0] = (Mon){ {0, 0, w, h}, {0, 0, w, h}, TRUE };
        g_nmons = 1;
    }
    qsort(g_mons, g_nmons, sizeof(Mon), mon_cmp);
}

/* ================================================================== resize core */
static void set_borderless(HWND h, BOOL on)
{
    LONG_PTR style = GetWindowLongPtrW(h, GWL_STYLE), nw;
    int i;
    if (on) {
        if (!(style & FRAME_BITS)) return;
        for (i = 0; i < g_nsaved && g_saved[i].hwnd != h; i++) {}
        if (i == g_nsaved && g_nsaved < 256) { g_saved[g_nsaved].hwnd = h; g_saved[g_nsaved].style = style; g_nsaved++; }
        nw = style & ~(LONG_PTR)FRAME_BITS;
    } else {
        nw = style | FRAME_BITS;
        for (i = 0; i < g_nsaved; i++) {
            if (g_saved[i].hwnd == h) { nw = g_saved[i].style; g_saved[i] = g_saved[--g_nsaved]; break; }
        }
        if (nw == style) return;
    }
    SetWindowLongPtrW(h, GWL_STYLE, nw);
    SetWindowPos(h, NULL, 0, 0, 0, 0, BASE_FLAGS | SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED);
}

static BOOL was_stripped(HWND h)
{
    for (int i = 0; i < g_nsaved; i++) if (g_saved[i].hwnd == h) return TRUE;
    return FALSE;
}

static BOOL close_size(const Rc *a, const Rc *b) { return abs(a->w - b->w) <= 2 && abs(a->h - b->h) <= 2; }

static BOOL force_resize(HWND h, int x, int y, int w, int hh, BOOL borderless,
                         BOOL visible_frame, int settle_ms, const wchar_t **note)
{
    Rc target, now, outer, frame;
    UINT flags = BASE_FLAGS;
    int attempt;
    *note = L"";
    if (!IsWindow(h)) { *note = L"window no longer exists"; return FALSE; }
    if (IsIconic(h) || IsZoomed(h)) ShowWindow(h, SW_RESTORE);
    if (borderless) set_borderless(h, TRUE);
    else if (was_stripped(h)) set_borderless(h, FALSE);   /* option now off: give back the title bar we took */
    if (w < 1) w = 1;
    if (hh < 1) hh = 1;
    target = (Rc){ x, y, w, hh };
    if (visible_frame && get_rect(h, &outer) && get_frame_rect(h, &frame)) {
        int l = frame.x - outer.x, t = frame.y - outer.y;
        int r = (outer.x + outer.w) - (frame.x + frame.w);
        int b = (outer.y + outer.h) - (frame.y + frame.h);
        if (l >= 0 && t >= 0 && r >= 0 && b >= 0 && l < 40 && t < 40 && r < 40 && b < 40)
            target = (Rc){ x - l, y - t, w + l + r, hh + t + b };
    }
    if (IsHungAppWindow(h)) flags |= SWP_ASYNCWINDOWPOS | SWP_NOSENDCHANGING;
    for (attempt = 0; attempt < 2; attempt++) {
        UINT extra = attempt ? SWP_NOSENDCHANGING : 0;
        SetLastError(0);
        if (!SetWindowPos(h, NULL, target.x, target.y, target.w, target.h, flags | extra)
            && GetLastError() == ERROR_ACCESS_DENIED) {
            *note = L"access denied: that app runs as administrator, so run App Resizer as administrator too";
            return FALSE;
        }
        if (get_rect(h, &now) && close_size(&now, &target)) break;
    }
    if (attempt == 2) *note = L"the app or Windows refused that size";
    if (settle_ms > 0) {
        Sleep(settle_ms);
        if (get_rect(h, &now) && !close_size(&now, &target) && !**note)
            *note = L"the app resized itself back after the change";
    }
    BOOL ok = get_rect(h, &now) && close_size(&now, &target);
    if (ok) keep_track(h);
    return ok;
}

/* ================================================================== grid math */
static void splits(int total, int parts, int *out)
{
    int base = total / parts, extra = total % parts;
    for (int i = 0; i < parts; i++) out[i] = base + (i >= parts - extra ? 1 : 0);
}
static int full_cells(Rc area, int cols, int rows, int gap, Rc *out, int cap)
{
    int xs[64], ys[64], n = 0, y;
    int uw = area.w - gap * (cols + 1), uh = area.h - gap * (rows + 1);
    if (cols < 1 || rows < 1 || cols > 64 || rows > 64 || uw < cols || uh < rows) return 0;
    splits(uw, cols, xs);
    splits(uh, rows, ys);
    y = area.y + gap;
    for (int r = 0; r < rows; r++) {
        int x = area.x + gap;
        for (int c = 0; c < cols; c++) {
            if (n < cap) out[n++] = (Rc){ x, y, xs[c], ys[r] };
            x += xs[c] + gap;
        }
        y += ys[r] + gap;
    }
    return n;
}
/* the grid's cells at the chosen window size: Fit screen fills the screen; Small, Smaller and Custom
 * make every window the same smaller size and pack them from the top left, so they never overlap */
static int cell_rects(Rc area, int cols, int rows, int gap, Rc *out, int cap)
{
    int n = full_cells(area, cols, rows, gap, out, cap), w, h, minw = 1 << 30, minh = 1 << 30;
    g_size_capped = FALSE;
    if (n == 0 || g_size == SZ_FIT) return n;
    for (int i = 0; i < n; i++) { if (out[i].w < minw) minw = out[i].w; if (out[i].h < minh) minh = out[i].h; }
    if (g_size == SZ_SMALL) { w = minw * 3 / 4; h = minh * 3 / 4; }
    else if (g_size == SZ_SMALLER) { w = minw / 2; h = minh / 2; }
    else {
        w = g_cw > 0 ? g_cw : minw; h = g_ch > 0 ? g_ch : minh;
        if (w > minw || h > minh) g_size_capped = TRUE;
        if (w > minw) w = minw;
        if (h > minh) h = minh;
    }
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    for (int i = 0; i < n; i++) {
        int c = i % cols, r = i / cols;
        out[i] = (Rc){ area.x + gap + c * (w + gap), area.y + gap + r * (h + gap), w, h };
    }
    return n;
}
static void best_grid(int count, Rc area, BOOL favour169, int *cols_out, int *rows_out)
{
    double aspect = 16.0 / 9.0;
    long long best_score = -1;
    int best_empty = 0, best_bias = 0, bc = 1, br = 1;
    if (count < 1) { *cols_out = *rows_out = 1; return; }
    for (int cols = 1; cols <= 8; cols++) {
        for (int rows = 1; rows <= 6; rows++) {
            double cw, ch, score;
            if (cols * rows < count) continue;
            if ((cols - 1) * rows >= count || cols * (rows - 1) >= count) continue;
            cw = (double)area.w / cols; ch = (double)area.h / rows;
            if (favour169) {
                double a = cw < ch * aspect ? cw : ch * aspect;
                double b = ch < cw / aspect ? ch : cw / aspect;
                score = a * b;
            } else {
                score = cw * ch * ((cw < ch ? cw : ch) / (cw > ch ? cw : ch));
            }
            long long s = llround(score);
            int empty = -(cols * rows - count), bias = cols - rows;
            if (best_score < 0 || s > best_score || (s == best_score && (empty > best_empty ||
                (empty == best_empty && bias > best_bias)))) {
                best_score = s; best_empty = empty; best_bias = bias; bc = cols; br = rows;
            }
        }
    }
    if (best_score < 0) { bc = 8; br = 6; }
    *cols_out = bc; *rows_out = br;
}
static int pos_cmp(const void *a, const void *b)
{
    const WinInfo *x = a, *y = b;
    long ky1 = lround((x->rect.y + x->rect.h / 2.0) / 100.0), ky2 = lround((y->rect.y + y->rect.h / 2.0) / 100.0);
    double kx1 = x->rect.x + x->rect.w / 2.0, kx2 = y->rect.x + y->rect.w / 2.0;
    if (ky1 != ky2) return ky1 < ky2 ? -1 : 1;
    return kx1 < kx2 ? -1 : (kx1 > kx2 ? 1 : 0);
}

/* ================================================================== drawing */
/* rounded rectangle, anti-aliased by drawing at 4x and scaling down */
static void ss_rrect(HDC dc, int x, int y, int w, int h, int rad, COLORREF fill, COLORREF line, COLORREF behind)
{
    const int k = 4;
    BITMAPINFO bi = { 0 };
    void *bits;
    if (w <= 0 || h <= 0) return;
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w * k;
    bi.bmiHeader.biHeight = -h * k;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    HDC m = CreateCompatibleDC(dc);
    HBITMAP b = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!b) { DeleteDC(m); return; }
    HGDIOBJ ob = SelectObject(m, b);
    RECT all = { 0, 0, w * k, h * k };
    HBRUSH bb = CreateSolidBrush(behind);
    FillRect(m, &all, bb);
    DeleteObject(bb);
    HBRUSH fb = CreateSolidBrush(fill);
    HPEN pn = (line == fill) ? CreatePen(PS_NULL, 0, 0) : CreatePen(PS_INSIDEFRAME, k, line);
    HGDIOBJ obr = SelectObject(m, fb), opn = SelectObject(m, pn);
    RoundRect(m, 0, 0, w * k + 1, h * k + 1, rad * 2 * k, rad * 2 * k);
    SelectObject(m, obr); SelectObject(m, opn);
    DeleteObject(fb); DeleteObject(pn);
    SetStretchBltMode(dc, HALFTONE);
    SetBrushOrgEx(dc, 0, 0, NULL);
    StretchBlt(dc, x, y, w, h, m, 0, 0, w * k, h * k, SRCCOPY);
    SelectObject(m, ob);
    DeleteObject(b);
    DeleteDC(m);
}

/* same, nine-slice so big shapes stay cheap */
static void aa_rrect(HDC dc, RECT r, int rad, COLORREF fill, COLORREF line, COLORREF behind)
{
    int w = r.right - r.left, h = r.bottom - r.top;
    if (w <= 0 || h <= 0) return;
    if (rad * 2 > w) rad = w / 2;
    if (rad * 2 > h) rad = h / 2;
    int s = 2 * rad + 3, c = rad + 1;
    if (w < s + 2 || h < s + 2) { ss_rrect(dc, r.left, r.top, w, h, rad, fill, line, behind); return; }
    HDC m = CreateCompatibleDC(dc);
    HBITMAP b = CreateCompatibleBitmap(dc, s, s);
    HGDIOBJ ob = SelectObject(m, b);
    ss_rrect(m, 0, 0, s, s, rad, fill, line, behind);
    int L = r.left, Tp = r.top, R = r.right, B = r.bottom;
    SetStretchBltMode(dc, COLORONCOLOR);
    BitBlt(dc, L, Tp, c, c, m, 0, 0, SRCCOPY);
    BitBlt(dc, R - c, Tp, c, c, m, s - c, 0, SRCCOPY);
    BitBlt(dc, L, B - c, c, c, m, 0, s - c, SRCCOPY);
    BitBlt(dc, R - c, B - c, c, c, m, s - c, s - c, SRCCOPY);
    StretchBlt(dc, L + c, Tp, w - 2 * c, c, m, c, 0, 1, c, SRCCOPY);
    StretchBlt(dc, L + c, B - c, w - 2 * c, c, m, c, s - c, 1, c, SRCCOPY);
    StretchBlt(dc, L, Tp + c, c, h - 2 * c, m, 0, c, c, 1, SRCCOPY);
    StretchBlt(dc, R - c, Tp + c, c, h - 2 * c, m, s - c, c, c, 1, SRCCOPY);
    RECT mid = { L + c, Tp + c, R - c, B - c };
    HBRUSH fb = CreateSolidBrush(fill);
    FillRect(dc, &mid, fb);
    DeleteObject(fb);
    SelectObject(m, ob);
    DeleteObject(b);
    DeleteDC(m);
}

static void text(HDC dc, const wchar_t *s, RECT r, HFONT f, COLORREF col, UINT fmt)
{
    HGDIOBJ of = SelectObject(dc, f);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, col);
    DrawTextW(dc, s, -1, &r, fmt | DT_NOPREFIX);
    SelectObject(dc, of);
}

/* ================================================================== theme */
static BOOL system_dark(void)
{
    DWORD v = 1, sz = sizeof v;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &v, &sz) == ERROR_SUCCESS)
        return v == 0;
    return FALSE;
}

static void set_dark_titlebar(HWND h)
{
    BOOL on = g_dark;
    if (!h || !pDwmSetWindowAttribute) return;
    if (pDwmSetWindowAttribute(h, 20, &on, sizeof on) != S_OK)
        pDwmSetWindowAttribute(h, 19, &on, sizeof on);
}

static void theme_controls(HWND win)
{
    for (int i = 0; i < NCTL; i++) {
        Ctl *c = &g_ctl[i];
        if (!c->hwnd || win_of(c) != win) continue;
        if (c->kind == K_COMBO || c->kind == K_COMBO_EDIT)
            SetWindowTheme(c->hwnd, g_dark ? L"DarkMode_CFD" : NULL, NULL);
        else if (c->kind == K_EDIT)
            SetWindowTheme(c->hwnd, g_dark ? L"DarkMode_Explorer" : NULL, NULL);
    }
    set_dark_titlebar(win);
    RedrawWindow(win, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
}

static void apply_theme(void)
{
    COLORREF a = ACCENTS[g_accent % 6];
    g_dark = g_theme == 2 || (g_theme == 0 && system_dark());
    /* Windows 11 style neutrals: soft background, white or raised cards, thin strokes */
    if (g_dark) {
        T.bg = RGB(0x1C, 0x1C, 0x1C);       T.card = RGB(0x27, 0x27, 0x27);   T.border = RGB(0x33, 0x33, 0x33);
        T.text = RGB(0xF2, 0xF2, 0xF2);     T.sub = RGB(0xA8, 0xA8, 0xA8);
        T.btn = RGB(0x32, 0x32, 0x32);      T.btnHover = RGB(0x3A, 0x3A, 0x3A); T.btnDown = RGB(0x2C, 0x2C, 0x2C);
        T.btnLine = RGB(0x40, 0x40, 0x40);
        T.edit = RGB(0x1F, 0x1F, 0x1F);     T.editBorder = RGB(0x45, 0x45, 0x45);
        T.toggleOff = RGB(0xA0, 0xA0, 0xA0);
        T.desk = RGB(0x16, 0x16, 0x16);     T.taskbar = RGB(0x0E, 0x0E, 0x0E);
        T.cellEmpty = RGB(0x30, 0x30, 0x30); T.cellLine = RGB(0x3C, 0x3C, 0x3C);
        T.track = RGB(0x1F, 0x1F, 0x1F);    T.tabSel = RGB(0x3A, 0x3A, 0x3A); T.chip = RGB(0x33, 0x33, 0x33);
    } else {
        T.bg = RGB(0xF3, 0xF3, 0xF3);       T.card = RGB(0xFF, 0xFF, 0xFF);   T.border = RGB(0xE5, 0xE5, 0xE5);
        T.text = RGB(0x1B, 0x1B, 0x1B);     T.sub = RGB(0x61, 0x61, 0x61);
        T.btn = RGB(0xFB, 0xFB, 0xFB);      T.btnHover = RGB(0xF3, 0xF3, 0xF3); T.btnDown = RGB(0xEB, 0xEB, 0xEB);
        T.btnLine = RGB(0xDC, 0xDC, 0xDC);
        T.edit = RGB(0xFF, 0xFF, 0xFF);     T.editBorder = RGB(0xD0, 0xD0, 0xD0);
        T.toggleOff = RGB(0x80, 0x80, 0x80);
        T.desk = RGB(0xF0, 0xF2, 0xF5);     T.taskbar = RGB(0xD9, 0xDD, 0xE3);
        T.cellEmpty = RGB(0xF3, 0xF3, 0xF3); T.cellLine = RGB(0xDE, 0xDE, 0xDE);
        T.track = RGB(0xEE, 0xEE, 0xEE);    T.tabSel = RGB(0xFF, 0xFF, 0xFF); T.chip = RGB(0xF3, 0xF3, 0xF3);
    }
    T.accent = a;
    T.accentHover = g_dark ? mix(a, RGB(255, 255, 255), 0.12) : mix(a, RGB(0, 0, 0), 0.10);
    T.accentText = RGB(255, 255, 255);
    if (g_br_bg) DeleteObject(g_br_bg);
    if (g_br_card) DeleteObject(g_br_card);
    if (g_br_edit) DeleteObject(g_br_edit);
    g_br_bg = CreateSolidBrush(T.bg);
    g_br_card = CreateSolidBrush(T.card);
    g_br_edit = CreateSolidBrush(T.edit);
    if (g_main) theme_controls(g_main);
    if (g_settings) theme_controls(g_settings);
}

static int CALLBACK font_found(const LOGFONTW *lf, const TEXTMETRICW *tm, DWORD type, LPARAM lp)
{
    (void)lf; (void)tm; (void)type;
    *(BOOL *)lp = TRUE;
    return 0;
}

static BOOL have_font(const wchar_t *face)
{
    LOGFONTW lf = { 0 };
    BOOL found = FALSE;
    HDC dc = GetDC(NULL);
    lf.lfCharSet = DEFAULT_CHARSET;
    lstrcpynW(lf.lfFaceName, face, LF_FACESIZE);
    EnumFontFamiliesExW(dc, &lf, font_found, (LPARAM)&found, 0);
    ReleaseDC(NULL, dc);
    return found;
}

/* a font of a family at a pixel size; semibold picks the family's own Semibold face when there is one */
static HFONT make_font(const wchar_t *face, int px, BOOL semibold)
{
    LOGFONTW lf = { 0 };
    wchar_t sb[LF_FACESIZE];
    lf.lfHeight = -S(px);
    lf.lfWeight = FW_NORMAL;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = CLEARTYPE_QUALITY;
    lstrcpynW(lf.lfFaceName, face, LF_FACESIZE);
    if (semibold) {
        swprintf(sb, LF_FACESIZE, L"%ls Semibold", face);
        if (have_font(sb)) lstrcpynW(lf.lfFaceName, sb, LF_FACESIZE);
        else lf.lfWeight = FW_SEMIBOLD;
    }
    return CreateFontIndirectW(&lf);
}

/* Segoe UI Variable on Windows 11 (the system's own UI font), Segoe UI on Windows 10 */
static void make_fonts(void)
{
    HFONT *fs[5] = { &g_font, &g_font_bold, &g_font_title, &g_font_small, &g_font_icon };
    for (int i = 0; i < 5; i++) if (*fs[i]) { DeleteObject(*fs[i]); *fs[i] = NULL; }
    BOOL var = have_font(L"Segoe UI Variable Text");
    const wchar_t *body = var ? L"Segoe UI Variable Text" : L"Segoe UI";
    const wchar_t *disp = var ? L"Segoe UI Variable Display" : L"Segoe UI";
    const wchar_t *small = var ? L"Segoe UI Variable Small" : L"Segoe UI";
    if (var && !have_font(disp)) disp = body;
    if (var && !have_font(small)) small = body;
    g_font = make_font(body, 14, FALSE);
    g_font_bold = make_font(body, 14, TRUE);
    g_font_title = make_font(disp, 20, TRUE);
    g_font_small = make_font(small, 12, FALSE);
    {
        const wchar_t *ic = have_font(L"Segoe Fluent Icons") ? L"Segoe Fluent Icons"
                          : have_font(L"Segoe MDL2 Assets") ? L"Segoe MDL2 Assets" : NULL;
        g_font_icon = ic ? make_font(ic, 14, FALSE) : NULL;
    }
    {
        HDC dc = GetDC(NULL);
        HGDIOBJ of = SelectObject(dc, g_font);
        TEXTMETRICW tm;
        GetTextMetricsW(dc, &tm);
        g_font_h = tm.tmHeight;
        SelectObject(dc, of);
        ReleaseDC(NULL, dc);
    }
}

/* ================================================================== settings file */
static void ini_path(void)
{
    wchar_t dir[MAX_PATH];
    if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_APPDATA, NULL, 0, dir))) {
        lstrcatW(dir, L"\\AppResizer");
        CreateDirectoryW(dir, NULL);
        swprintf(g_ini, MAX_PATH, L"%ls\\settings.ini", dir);
    } else {
        lstrcpyW(g_ini, L"AppResizer.ini");
    }
}
static int ini_int(const wchar_t *k, int def) { return (int)GetPrivateProfileIntW(L"AppResizer", k, def, g_ini); }
static void ini_get(const wchar_t *k, const wchar_t *def, wchar_t *out, int cap)
{ GetPrivateProfileStringW(L"AppResizer", k, def, out, cap, g_ini); }
static void ini_set(const wchar_t *k, const wchar_t *v) { WritePrivateProfileStringW(L"AppResizer", k, v, g_ini); }
static void ini_set_int(const wchar_t *k, int v) { wchar_t b[32]; swprintf(b, 32, L"%d", v); ini_set(k, b); }

static void get_text(int id, wchar_t *buf, int cap)
{
    buf[0] = 0;
    if (!ctl(id)) return;
    GetWindowTextW(ctl(id), buf, cap);
    int n = lstrlenW(buf);
    while (n > 0 && (buf[n - 1] == L' ' || buf[n - 1] == L'\t')) buf[--n] = 0;
    int s = 0;
    while (buf[s] == L' ') s++;
    if (s) memmove(buf, buf + s, (n - s + 1) * sizeof(wchar_t));
}
static int get_int(int id, int def)
{
    wchar_t b[32];
    get_text(id, b, 32);
    return b[0] ? _wtoi(b) : def;
}
static void set_int(int id, int v) { wchar_t b[32]; swprintf(b, 32, L"%d", v); SetWindowTextW(ctl(id), b); }

static void save_settings(void)
{
    wchar_t b[MAX_PATH];
    get_text(ID_APP, b, MAX_PATH); ini_set(L"app", b);
    if (g_auto) ini_set(L"grid", L"Auto");
    else { swprintf(b, 32, L"%dx%d", g_cols, g_rows); ini_set(L"grid", b); }
    ini_set_int(L"gap", get_int(ID_GAP, 0));
    ini_set_int(L"screen", (int)SendMessageW(ctl(ID_SCREEN), CB_GETCURSEL, 0, 0));
    ini_set_int(L"borderless", checked(ID_BORDERLESS));
    ini_set_int(L"taskbar", checked(ID_TASKBAR));
    ini_set_int(L"favour169", checked(ID_169));
    ini_set_int(L"one_borderless", checked(ID_ONE_BORDERLESS));
    ini_set_int(L"drag_unlock", checked(ID_DRAG_UNLOCK));
    ini_set_int(L"swap_drop", checked(ID_SWAP));
    ini_set_int(L"cell_size", g_size);
    ini_set_int(L"cell_w", g_cw);
    ini_set_int(L"cell_h", g_ch);
    ini_set_int(L"w", get_int(ID_W, 640));
    ini_set_int(L"h", get_int(ID_H, 360));
    ini_set_int(L"theme", g_theme);
    ini_set_int(L"accent", g_accent);
    ini_set_int(L"topmost", g_topmost);
    ini_set_int(L"close_min", g_close_min);
    ini_set_int(L"hotkeys", g_hotkeys);
    ini_set_int(L"page", g_page);
}

static void load_settings(void)
{
    wchar_t b[MAX_PATH];
    ini_get(L"app", L"RobloxPlayerBeta.exe", b, MAX_PATH); SetWindowTextW(ctl(ID_APP), b);
    ini_get(L"grid", L"Auto", b, MAX_PATH);
    {
        int c = 0, r = 0;
        g_auto = TRUE;
        if (swscanf(b, L"%dx%d", &c, &r) == 2 && c >= 1 && r >= 1 && c <= 8 && r <= 6) { g_auto = FALSE; g_cols = c; g_rows = r; }
    }
    ini_get(L"gap", L"0", b, MAX_PATH); SetWindowTextW(ctl(ID_GAP), b);
    ini_get(L"w", L"640", b, MAX_PATH); SetWindowTextW(ctl(ID_W), b);
    ini_get(L"h", L"360", b, MAX_PATH); SetWindowTextW(ctl(ID_H), b);
    SetWindowTextW(ctl(ID_X), L"0");
    SetWindowTextW(ctl(ID_Y), L"0");
    set_state(ID_BORDERLESS, ini_int(L"borderless", 0));
    set_state(ID_TASKBAR, ini_int(L"taskbar", 1));
    set_state(ID_169, ini_int(L"favour169", 1));
    set_state(ID_ONE_BORDERLESS, ini_int(L"one_borderless", 0));
    set_state(ID_DRAG_UNLOCK, ini_int(L"drag_unlock", 0));
    set_state(ID_SWAP, ini_int(L"swap_drop", 1));
    g_size = ini_int(L"cell_size", SZ_FIT);
    if (g_size < SZ_FIT || g_size > SZ_CUSTOM) g_size = SZ_FIT;
    g_cw = ini_int(L"cell_w", 0);
    g_ch = ini_int(L"cell_h", 0);
    if (g_size == SZ_CUSTOM) {
        g_filling = TRUE;
        if (g_cw > 0) set_int(ID_CW, g_cw);
        if (g_ch > 0) set_int(ID_CH, g_ch);
        g_filling = FALSE;
    }
    set_state(ID_AUTO, g_auto);
}

/* ================================================================== status & preview */
static void status(const wchar_t *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf(g_status, 511, fmt, ap);
    g_status[511] = 0;
    va_end(ap);
    for (int i = 0; i < NCTL; i++) if (g_ctl[i].kind == K_STATUS && g_main) {
        RECT r = srect(&g_ctl[i]);
        InvalidateRect(g_main, &r, FALSE);
    }
}

static int current_screen(void)
{
    int s = ctl(ID_SCREEN) ? (int)SendMessageW(ctl(ID_SCREEN), CB_GETCURSEL, 0, 0) : 0;
    if (g_nmons == 0) load_monitors();
    return (s < 0 || s >= g_nmons) ? 0 : s;
}
static Rc tile_area(int scr) { return checked(ID_TASKBAR) ? g_mons[scr].work : g_mons[scr].bounds; }

static void normalise_app(wchar_t *app)
{
    if (app[0] && !wcschr(app, L'.')) lstrcatW(app, L".exe");
}

static void recount(void)
{
    wchar_t app[MAX_PATH];
    get_text(ID_APP, app, MAX_PATH);
    normalise_app(app);
    g_app_count = 0;
    for (int i = 0; i < g_ncache; i++) if (app[0] && lstrcmpiW(g_cache[i].proc, app) == 0) g_app_count++;
}

/* which of the app's windows sits in which cell of the grid the preview shows (by its centre) */
static void map_cells(const Rc *cells, int n)
{
    wchar_t app[MAX_PATH];
    get_text(ID_APP, app, MAX_PATH);
    normalise_app(app);
    memset(g_cell_h, 0, sizeof g_cell_h);
    g_any_placed = FALSE;
    for (int i = 0; i < g_ncache && app[0]; i++) {
        if (lstrcmpiW(g_cache[i].proc, app) || IsIconic(g_cache[i].hwnd)) continue;
        for (int j = 0; j < n && j < 64; j++)
            if (!g_cell_h[j] && center_in(g_cache[i].rect, cells[j])) { g_cell_h[j] = g_cache[i].hwnd; g_any_placed = TRUE; break; }
    }
    if (g_swap_sel >= n || (g_swap_sel >= 0 && !g_cell_h[g_swap_sel])) { g_swap_sel = -1; hint_hide(); }
}

static void update_preview(void)
{
    wchar_t app[MAX_PATH];
    Rc cells[64];
    int scr = current_screen(), ac, ar, gap = get_int(ID_GAP, 0);
    Rc area = tile_area(scr);
    if (gap < 0) gap = 0;
    get_text(ID_APP, app, MAX_PATH);
    normalise_app(app);
    best_grid(g_app_count > 0 ? g_app_count : 1, area, checked(ID_169), &ac, &ar);
    if (g_hc > 0) { g_pc = g_hc; g_pr = g_hr; }
    else if (g_auto) { g_pc = ac; g_pr = ar; }
    else { g_pc = g_cols; g_pr = g_rows; }

    if (g_auto) swprintf(g_pick_label, 64, L"Auto: %d " TIMES L" %d", ac, ar);
    else swprintf(g_pick_label, 64, L"%d " TIMES L" %d", g_cols, g_rows);

    int n = cell_rects(area, g_pc, g_pr, gap, cells, 64);
    int cw = n ? cells[0].w : 0, ch = n ? cells[0].h : 0, total = g_pc * g_pr;
    map_cells(cells, n);
    for (int i = 0; i < 4; i++) set_state(ID_SZ_FIT + i, g_size == i);
    if (n && g_size != SZ_CUSTOM) {   /* show the size each preset gives */
        g_filling = TRUE;
        if (get_int(ID_CW, -1) != cw) set_int(ID_CW, cw);
        if (get_int(ID_CH, -1) != ch) set_int(ID_CH, ch);
        g_filling = FALSE;
    }
    if (!n) swprintf(g_caption, 256, L"That gap is too big for %d " TIMES L" %d on this screen.", g_pc, g_pr);
    else if (g_hc > 0)
        swprintf(g_caption, 256, L"Click to use %d " TIMES L" %d: each window %d " TIMES L" %d px.", g_pc, g_pr, cw, ch);
    else if (g_swap_sel >= 0)
        swprintf(g_caption, 256, L"Window %d picked. Click another spot to swap, or the same one to cancel.", g_swap_sel + 1);
    else if (g_size_capped)
        swprintf(g_caption, 256, L"Custom size is bigger than a %d " TIMES L" %d cell, so each window is %d " TIMES L" %d px.",
                 g_pc, g_pr, cw, ch);
    else if (g_any_placed)
        swprintf(g_caption, 256, L"To swap two windows, click one numbered spot, then another.");
    else if (g_app_count == 0)
        swprintf(g_caption, 256, L"No %ls windows open yet. Each would be %d " TIMES L" %d px.",
                 app[0] ? app : L"app", cw, ch);
    else {
        int off = swprintf(g_caption, 256, L"%d window%ls of %ls, each %d " TIMES L" %d px.", g_app_count,
                           g_app_count == 1 ? L"" : L"s", app, cw, ch);
        if (g_app_count > total)
            swprintf(g_caption + off, 256 - off, L" %d won't fit: pick a bigger grid.", g_app_count - total);
    }
    set_state(ID_AUTO, g_auto);
    invalidate_ctl(ID_PICKER);
    invalidate_ctl(ID_PREVIEW);
    for (int i = 0; i < NCTL && g_main; i++)
        if (g_ctl[i].win == 0 && (g_ctl[i].kind == K_DYN || g_ctl[i].kind == K_DYNSUB)) {
            RECT r = srect(&g_ctl[i]);
            InvalidateRect(g_main, &r, FALSE);
        }
}

static void draw_picker(HDC dc, RECT r)
{
    int cell = S(PICK_CELL), gap = S(PICK_GAP), sc, sr;
    BOOL hovering = g_hc > 0;
    COLORREF on;
    if (hovering) { sc = g_hc; sr = g_hr; on = T.accent; }
    else if (!g_auto) { sc = g_cols; sr = g_rows; on = T.accent; }
    else { sc = g_pc; sr = g_pr; on = mix(T.accent, T.card, 0.45); }
    for (int row = 0; row < 6; row++) {
        for (int col = 0; col < 8; col++) {
            RECT c = { r.left + col * (cell + gap), r.top + row * (cell + gap), 0, 0 };
            c.right = c.left + cell; c.bottom = c.top + cell;
            BOOL in = col < sc && row < sr;
            aa_rrect(dc, c, S(4), in ? on : T.cellEmpty, in ? on : T.cellLine, T.card);
        }
    }
}

/* the preview's cells in client coordinates; returns how many */
static int preview_cells(RECT r, RECT *out, RECT *screen, RECT *desk)
{
    int scr = current_screen();
    Mon *m = &g_mons[scr];
    Rc area = tile_area(scr), cells[64];
    int gap = get_int(ID_GAP, 0), rw = r.right - r.left, rh = r.bottom - r.top;
    double sc = (double)rw / m->bounds.w;
    if ((double)rh / m->bounds.h < sc) sc = (double)rh / m->bounds.h;
    int mw = (int)(m->bounds.w * sc), mh = (int)(m->bounds.h * sc);
    int ox = r.left + (rw - mw) / 2, oy = r.top + (rh - mh) / 2;
    if (gap < 0) gap = 0;
    if (screen) *screen = (RECT){ ox, oy, ox + mw, oy + mh };
    if (desk) {   /* desktop = the tiling area; what is left of the screen shows as the taskbar */
        desk->left = ox + (int)((area.x - m->bounds.x) * sc);
        desk->top = oy + (int)((area.y - m->bounds.y) * sc);
        desk->right = ox + (int)((area.x + area.w - m->bounds.x) * sc);
        desk->bottom = oy + (int)((area.y + area.h - m->bounds.y) * sc);
    }
    int n = cell_rects(area, g_pc, g_pr, gap, cells, 64), in = S(2) > 1 ? S(2) : 1;
    for (int i = 0; i < n; i++) {
        out[i].left = ox + (int)((cells[i].x - m->bounds.x) * sc) + in;
        out[i].top = oy + (int)((cells[i].y - m->bounds.y) * sc) + in;
        out[i].right = ox + (int)((cells[i].x + cells[i].w - m->bounds.x) * sc) - in;
        out[i].bottom = oy + (int)((cells[i].y + cells[i].h - m->bounds.y) * sc) - in;
    }
    return n;
}

static void draw_preview(HDC dc, RECT r)
{
    RECT scr_r, a, c[64];
    int n = preview_cells(r, c, &scr_r, &a);
    aa_rrect(dc, scr_r, S(6), T.taskbar, T.taskbar, T.card);
    aa_rrect(dc, a, S(5), T.desk, T.desk, T.taskbar);
    for (int i = 0; i < n; i++) {
        /* tiled: the cells that hold a window; not tiled yet: how many would fill */
        BOOL filled = g_any_placed ? g_cell_h[i] != NULL : i < g_app_count;
        BOOL sel = i == g_swap_sel;
        COLORREF fill = sel ? T.accentText : filled ? T.accent : T.cellEmpty;
        aa_rrect(dc, c[i], S(3), fill, sel || filled ? T.accent : T.cellLine, T.desk);
        if (c[i].bottom - c[i].top >= S(12) && c[i].right - c[i].left >= S(14)) {
            wchar_t num[8];
            swprintf(num, 8, L"%d", i + 1);
            text(dc, num, c[i], sel ? g_font_bold : g_font_small, sel ? T.accent : filled ? T.accentText : T.sub,
                 DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
    }
}

/* Windows 11 style focus underline for text fields */
static void focus_bar(HDC dc, RECT r)
{
    RECT b = { r.left + S(4), r.bottom - S(2), r.right - S(4), r.bottom };
    HBRUSH br = CreateSolidBrush(T.accent);
    FillRect(dc, &b, br);
    DeleteObject(br);
}

/* hotkey list: one "keys<TAB>what it does" per line, keys drawn as small key caps */
static void draw_keys(HDC dc, const wchar_t *s, RECT r)
{
    int y = r.top, row = S(26);
    while (*s) {
        const wchar_t *nl = wcschr(s, L'\n'), *tab = wcschr(s, L'\t');
        int len = nl ? (int)(nl - s) : lstrlenW(s);
        if (tab && tab - s < len) {
            wchar_t keys[64], what[160];
            int kl = (int)(tab - s);
            lstrcpynW(keys, s, kl + 1 < 64 ? kl + 1 : 64);
            lstrcpynW(what, tab + 1, len - kl < 160 ? len - kl : 160);
            RECT k = { r.left, y + S(2), r.left, y + row - S(2) };
            HGDIOBJ of = SelectObject(dc, g_font_small);
            SIZE sz;
            GetTextExtentPoint32W(dc, keys, lstrlenW(keys), &sz);
            SelectObject(dc, of);
            k.right = k.left + sz.cx + S(16);
            aa_rrect(dc, k, S(4), T.chip, T.border, T.card);
            text(dc, keys, k, g_font_small, T.text, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            RECT w = { r.left + S(130), y, r.right, y + row };
            text(dc, what, w, g_font, T.sub, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            y += row;
        }
        s += len;
        if (*s) s++;
    }
}

/* small chevron for drop-down boxes */
static void chevron(HDC dc, int cx, int cy, COLORREF col)
{
    int a = S(4) > 3 ? S(4) : 3, w = S(1) > 1 ? S(1) : 1;
    HPEN pn = CreatePen(PS_SOLID, w, col);
    HGDIOBJ op = SelectObject(dc, pn);
    POINT p[3] = { { cx - a, cy - a / 2 }, { cx, cy + a / 2 }, { cx + a + 1, cy - a / 2 - 1 } };
    Polyline(dc, p, 3);
    SelectObject(dc, op);
    DeleteObject(pn);
}

/* ================================================================== painting */
static void paint_window(HWND hwnd, int win)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT cr;
    GetClientRect(hwnd, &cr);
    HDC m = CreateCompatibleDC(dc);
    HBITMAP b = CreateCompatibleBitmap(dc, cr.right, cr.bottom);
    HGDIOBJ ob = SelectObject(m, b);
    FillRect(m, &cr, g_br_bg);
    for (int i = 0; i < NCTL; i++) {
        Ctl *c = &g_ctl[i];
        if (c->win != win || !visible(c)) continue;
        RECT r = srect(c);
        switch (c->kind) {
        case K_CARD: aa_rrect(m, r, S(8), T.card, T.border, T.bg); break;
        case K_HEADER:
            text(m, c->text, r, g_font_title, T.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            if (win == 0) {   /* version after the name, sharing its baseline */
                RECT t = r;
                HGDIOBJ of = SelectObject(m, g_font_title);
                DrawTextW(m, c->text, -1, &t, DT_LEFT | DT_SINGLELINE | DT_CALCRECT | DT_NOPREFIX);
                SelectObject(m, of);
                RECT v = { t.right + S(8), r.top + S(3), r.right, r.bottom };
                text(m, L"v" APP_VERSION, v, g_font_small, T.sub, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            }
            break;
        case K_TRACK: aa_rrect(m, r, S(7), T.track, g_dark ? T.track : T.border, c->oncard ? T.card : T.bg); break;
        case K_TITLE: text(m, c->text, r, g_font_bold, T.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE); break;
        case K_TEXT: text(m, c->text, r, g_font, T.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE); break;
        case K_DYN: text(m, c->text, r, g_font_bold, T.accent, DT_LEFT | DT_VCENTER | DT_SINGLELINE); break;
        case K_SUB: case K_DYNSUB: text(m, c->text, r, g_font_small, T.sub, DT_LEFT | DT_WORDBREAK); break;
        case K_KEYS: draw_keys(m, c->text, r); break;
        case K_STATUS: {
            RECT line = { r.left, r.top, r.right, r.top + 1 };
            HBRUSH lb = CreateSolidBrush(T.border);
            FillRect(m, &line, lb);
            DeleteObject(lb);
            int d = S(8), dy = r.top + (r.bottom - r.top - d) / 2;
            ss_rrect(m, r.left + S(20), dy, d, d, d / 2, T.accent, T.accent, T.bg);
            r.left += S(36);
            r.right -= S(16);
            text(m, c->text, r, g_font, T.sub, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            break;
        }
        case K_EDIT: {
            BOOL focus = c->hwnd && GetFocus() == c->hwnd;
            aa_rrect(m, r, S(5), T.edit, focus ? mix(T.editBorder, T.accent, 0.5) : T.editBorder, T.card);
            if (focus) focus_bar(m, r);
            break;
        }
        case K_PICKER: draw_picker(m, r); break;
        case K_PREVIEW: draw_preview(m, r); break;
        }
    }
    BitBlt(dc, ps.rcPaint.left, ps.rcPaint.top, ps.rcPaint.right - ps.rcPaint.left, ps.rcPaint.bottom - ps.rcPaint.top,
           m, ps.rcPaint.left, ps.rcPaint.top, SRCCOPY);
    SelectObject(m, ob);
    DeleteObject(b);
    DeleteDC(m);
    EndPaint(hwnd, &ps);
}

static void draw_item(DRAWITEMSTRUCT *d)
{
    Ctl *c = find_hwnd(d->hwndItem);
    if (!c) return;
    RECT rc = d->rcItem;
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    COLORREF behind = c->kind == K_TAB ? T.track : c->oncard ? T.card : T.bg;
    BOOL down = (d->itemState & ODS_SELECTED) != 0, focus = (d->itemState & ODS_FOCUS) && !(d->itemState & ODS_NOFOCUSRECT);
    HDC m = CreateCompatibleDC(d->hDC);
    HBITMAP b = CreateCompatibleBitmap(d->hDC, w, h);
    HGDIOBJ ob = SelectObject(m, b);
    RECT all = { 0, 0, w, h };
    HBRUSH bb = CreateSolidBrush(behind);
    FillRect(m, &all, bb);
    DeleteObject(bb);

    switch (c->kind) {
    case K_BTN: case K_PRIMARY: case K_SEG: case K_GHOST: {
        BOOL accent = c->kind == K_PRIMARY || (c->kind == K_SEG && c->state);
        COLORREF fill, line, fg, fg2;
        if (accent) {
            fill = down ? mix(T.accent, behind, 0.15) : c->hover ? T.accentHover : T.accent;
            line = fill; fg = T.accentText; fg2 = mix(T.accentText, fill, 0.30);
        } else if (c->kind == K_GHOST) {
            fill = down ? T.btnDown : c->hover ? (g_dark ? T.btnHover : T.btnDown) : behind;
            line = fill; fg = T.text; fg2 = T.text;
        } else {
            fill = down ? T.btnDown : (c->hover ? T.btnHover : T.btn);
            line = T.btnLine; fg = down ? T.sub : T.text; fg2 = T.sub;
        }
        if (fill != behind) aa_rrect(m, all, S(5), fill, line, behind);
        /* "a\tb": K_PRIMARY shows b as a dimmer hotkey hint after the label; K_GHOST uses a as an icon glyph */
        const wchar_t *tab = wcschr(c->text, L'\t');
        if (!tab) {
            text(m, c->text, all, accent ? g_font_bold : g_font, fg, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        } else {
            wchar_t first[64];
            const wchar_t *second = tab + 1;
            int fl = (int)(tab - c->text);
            lstrcpynW(first, c->text, fl + 1 < 64 ? fl + 1 : 64);
            BOOL icon = c->kind == K_GHOST;
            HFONT f1 = icon ? g_font_icon : g_font_bold, f2 = icon ? g_font : g_font_small;
            SIZE s1 = { 0 }, s2;
            HGDIOBJ of = SelectObject(m, f2);
            GetTextExtentPoint32W(m, second, lstrlenW(second), &s2);
            if (f1) { SelectObject(m, f1); GetTextExtentPoint32W(m, first, lstrlenW(first), &s1); }
            SelectObject(m, of);
            int gap = f1 ? (icon ? S(8) : S(10)) : 0, x = (w - s1.cx - gap - s2.cx) / 2;
            if (f1) {
                RECT r1 = { x, 0, x + s1.cx, h };
                text(m, first, r1, f1, fg, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            }
            RECT r2 = { x + s1.cx + gap, 0, w, h };
            text(m, second, r2, f2, icon ? fg : fg2, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        }
        if (focus) {
            RECT f = all;
            InflateRect(&f, -S(3), -S(3));
            SetTextColor(m, fg);
            DrawFocusRect(m, &f);
        }
        break;
    }
    case K_TAB: {
        COLORREF fg = c->state ? T.text : (c->hover ? T.text : T.sub);
        if (c->state) {
            aa_rrect(m, all, S(5), T.tabSel, g_dark ? T.tabSel : T.border, behind);
            RECT bar = { w / 2 - S(8), h - S(4), w / 2 + S(8), h - S(1) };
            aa_rrect(m, bar, S(1), T.accent, T.accent, T.tabSel);
        } else if (c->hover || down) {
            aa_rrect(m, all, S(5), mix(T.track, T.text, 0.06), mix(T.track, T.text, 0.06), behind);
        }
        text(m, c->text, all, c->state ? g_font_bold : g_font, fg, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        if (focus) { RECT f = all; InflateRect(&f, -S(3), -S(3)); SetTextColor(m, fg); DrawFocusRect(m, &f); }
        break;
    }
    case K_TOGGLE: {   /* Windows 11 toggle switch */
        int tw = S(40), th = S(20), ty = (h - th) / 2, k = c->hover ? S(14) : S(12);
        RECT tr = { 0, ty, tw, ty + th };
        if (c->state) {
            COLORREF track = c->hover ? T.accentHover : T.accent;
            aa_rrect(m, tr, th / 2, track, track, behind);
            ss_rrect(m, tw - (th - k) / 2 - k, ty + (th - k) / 2, k, k, k / 2, RGB(255, 255, 255), RGB(255, 255, 255), track);
        } else {
            COLORREF in = c->hover ? mix(behind, T.text, 0.05) : behind;
            aa_rrect(m, tr, th / 2, in, T.toggleOff, behind);
            ss_rrect(m, (th - k) / 2, ty + (th - k) / 2, k, k, k / 2, T.toggleOff, T.toggleOff, in);
        }
        RECT lr = { tw + S(12), 0, w, h };
        text(m, c->text, lr, g_font, T.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        if (focus) { RECT f = { tw + S(8), 1, w - 1, h - 1 }; SetTextColor(m, T.text); DrawFocusRect(m, &f); }
        break;
    }
    case K_SWATCH: {
        COLORREF col = ACCENTS[(c->id - ID_ACC0) % 6];
        if (c->state) {
            ss_rrect(m, 0, 0, w, h, w / 2, T.text, T.text, behind);
            ss_rrect(m, S(2), S(2), w - S(4), h - S(4), (w - S(4)) / 2, behind, behind, T.text);
            ss_rrect(m, S(4), S(4), w - S(8), h - S(8), (w - S(8)) / 2, col, col, behind);
        } else {
            int in = c->hover ? S(2) : S(4);
            ss_rrect(m, in, in, w - 2 * in, h - 2 * in, (w - 2 * in) / 2, col, col, behind);
        }
        break;
    }
    }
    BitBlt(d->hDC, rc.left, rc.top, w, h, m, 0, 0, SRCCOPY);
    SelectObject(m, ob);
    DeleteObject(b);
    DeleteDC(m);
}

/* owner-drawn buttons: hover tracking and BM_GETCHECK/BM_SETCHECK on our own state */
static LRESULT CALLBACK btn_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref)
{
    (void)id; (void)ref;
    Ctl *c = find_hwnd(h);
    switch (msg) {
    case WM_MOUSEMOVE:
        if (c && !c->hover) {
            TRACKMOUSEEVENT t = { sizeof t, TME_LEAVE, h, 0 };
            c->hover = 1;
            TrackMouseEvent(&t);
            InvalidateRect(h, NULL, FALSE);
        }
        break;
    case WM_MOUSELEAVE:
        if (c) { c->hover = 0; InvalidateRect(h, NULL, FALSE); }
        break;
    case WM_ERASEBKGND:
        return 1;
    case BM_GETCHECK:
        return c ? c->state : 0;
    case BM_SETCHECK:
        if (c) { c->state = (int)wp; InvalidateRect(h, NULL, FALSE); }
        return 0;
    case WM_NCDESTROY:
        RemoveWindowSubclass(h, btn_proc, 1);
        break;
    }
    return DefSubclassProc(h, msg, wp, lp);
}

/* drop-down boxes: Windows draws them in the old style, so paint the closed box ourselves */
static void combo_fit_edit(HWND h)
{
    COMBOBOXINFO ci = { sizeof ci };
    RECT r;
    if (!GetComboBoxInfo(h, &ci) || !ci.hwndItem || ci.hwndItem == h) return;
    GetClientRect(h, &r);
    int eh = g_font_h + 2;
    SetWindowPos(ci.hwndItem, NULL, S(10), (r.bottom - eh) / 2, r.right - S(10) - S(32), eh,
                 SWP_NOZORDER | SWP_NOACTIVATE);
}

static void combo_paint(HWND h, Ctl *c)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(h, &ps);
    RECT cr;
    GetClientRect(h, &cr);
    int w = cr.right, ht = cr.bottom;
    HDC m = CreateCompatibleDC(dc);
    HBITMAP b = CreateCompatibleBitmap(dc, w, ht);
    HGDIOBJ ob = SelectObject(m, b);
    HWND f = GetFocus();
    BOOL focus = f == h || IsChild(h, f), dropped = (BOOL)SendMessageW(h, CB_GETDROPPEDSTATE, 0, 0);
    BOOL list = c && c->kind == K_COMBO;
    COLORREF fill = list && c->hover && !dropped ? (g_dark ? T.btnHover : T.btnHover) : (list ? T.btn : T.edit);
    COLORREF behind = c && !c->oncard ? T.bg : T.card;
    aa_rrect(m, cr, S(5), fill, focus || dropped ? mix(T.editBorder, T.accent, 0.5) : (list ? T.btnLine : T.editBorder), behind);
    if (list) {
        int i = (int)SendMessageW(h, CB_GETCURSEL, 0, 0);
        wchar_t buf[512] = L"";
        if (i >= 0 && SendMessageW(h, CB_GETLBTEXTLEN, i, 0) < 512) SendMessageW(h, CB_GETLBTEXT, i, (LPARAM)buf);
        RECT tr = { S(11), 0, w - S(32), ht };
        text(m, buf, tr, g_font, T.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    if (focus && !list) focus_bar(m, cr);
    chevron(m, w - S(16), ht / 2, T.sub);
    BitBlt(dc, 0, 0, w, ht, m, 0, 0, SRCCOPY);
    SelectObject(m, ob);
    DeleteObject(b);
    DeleteDC(m);
    EndPaint(h, &ps);
}

static LRESULT CALLBACK combo_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref)
{
    (void)id; (void)ref;
    Ctl *c = find_hwnd(h);
    LRESULT r;
    switch (msg) {
    case WM_PAINT: combo_paint(h, c); return 0;
    case WM_PRINTCLIENT: case WM_ERASEBKGND: return 1;
    case WM_MOUSEMOVE:
        if (c && !c->hover) {
            TRACKMOUSEEVENT t = { sizeof t, TME_LEAVE, h, 0 };
            c->hover = 1;
            TrackMouseEvent(&t);
            InvalidateRect(h, NULL, FALSE);
        }
        break;
    case WM_MOUSELEAVE:
        if (c) { c->hover = 0; InvalidateRect(h, NULL, FALSE); }
        break;
    case WM_SIZE: case WM_WINDOWPOSCHANGED: case WM_SETFONT:
        r = DefSubclassProc(h, msg, wp, lp);
        combo_fit_edit(h);
        return r;
    case WM_SETFOCUS: case WM_KILLFOCUS: case WM_ENABLE: case WM_KEYDOWN: case WM_KEYUP: case WM_CHAR:
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_MOUSEWHEEL: case WM_COMMAND:
    case CB_SETCURSEL: case CB_RESETCONTENT: case CB_SELECTSTRING: case CB_SHOWDROPDOWN:
        r = DefSubclassProc(h, msg, wp, lp);
        InvalidateRect(h, NULL, FALSE);
        return r;
    case WM_NCDESTROY:
        RemoveWindowSubclass(h, combo_proc, 2);
        break;
    }
    return DefSubclassProc(h, msg, wp, lp);
}

static void create_controls(HWND hwnd, int win)
{
    for (int i = 0; i < NCTL; i++) {
        Ctl *c = &g_ctl[i];
        DWORD st = WS_CHILD | WS_VISIBLE | WS_TABSTOP;
        if (c->win != win) continue;
        c->hwnd = NULL;
        c->hover = 0;
        switch (c->kind) {
        case K_COMBO:
            c->hwnd = CreateWindowExW(0, WC_COMBOBOXW, L"", st | WS_VSCROLL | CBS_DROPDOWNLIST,
                                      0, 0, 10, 10, hwnd, (HMENU)(INT_PTR)c->id, g_inst, NULL);
            SetWindowSubclass(c->hwnd, combo_proc, 2, 0);
            break;
        case K_COMBO_EDIT:
            c->hwnd = CreateWindowExW(0, WC_COMBOBOXW, L"", st | WS_VSCROLL | CBS_DROPDOWN | CBS_AUTOHSCROLL,
                                      0, 0, 10, 10, hwnd, (HMENU)(INT_PTR)c->id, g_inst, NULL);
            SetWindowSubclass(c->hwnd, combo_proc, 2, 0);
            break;
        case K_EDIT: {
            DWORD es = ES_AUTOHSCROLL | ((c->id == ID_X || c->id == ID_Y) ? 0 : ES_NUMBER);
            c->hwnd = CreateWindowExW(0, L"EDIT", L"", st | es, 0, 0, 10, 10, hwnd, (HMENU)(INT_PTR)c->id, g_inst, NULL);
            break;
        }
        case K_BTN: case K_PRIMARY: case K_SEG: case K_TAB: case K_GHOST: case K_TOGGLE: case K_SWATCH:
            c->hwnd = CreateWindowExW(0, L"BUTTON", c->text, st | BS_OWNERDRAW,
                                      0, 0, 10, 10, hwnd, (HMENU)(INT_PTR)c->id, g_inst, NULL);
            SetWindowSubclass(c->hwnd, btn_proc, 1, 0);
            break;
        }
    }
}

static void layout(HWND hwnd, int win)
{
    for (int i = 0; i < NCTL; i++) {
        Ctl *c = &g_ctl[i];
        if (c->win != win || !c->hwnd) continue;
        RECT r = srect(c);
        if (c->kind == K_EDIT) {
            int eh = g_font_h + 2;
            MoveWindow(c->hwnd, r.left + S(8), r.top + (r.bottom - r.top - eh) / 2, r.right - r.left - S(16), eh, FALSE);
        } else {
            MoveWindow(c->hwnd, r.left, r.top, r.right - r.left, r.bottom - r.top, FALSE);
        }
        SendMessageW(c->hwnd, WM_SETFONT, (WPARAM)g_font, FALSE);
        if (c->kind == K_COMBO || c->kind == K_COMBO_EDIT) {
            RECT wr;
            SendMessageW(c->hwnd, CB_SETITEMHEIGHT, (WPARAM)-1, S(26));
            SendMessageW(c->hwnd, CB_SETITEMHEIGHT, 0, g_font_h + S(8));
            GetWindowRect(c->hwnd, &wr);   /* make the closed box exactly the row height */
            if (wr.bottom - wr.top != S(32))
                SendMessageW(c->hwnd, CB_SETITEMHEIGHT, (WPARAM)-1, S(26) + S(32) - (wr.bottom - wr.top));
            combo_fit_edit(c->hwnd);
        }
        if (win == 0) ShowWindow(c->hwnd, visible(c) ? SW_SHOW : SW_HIDE);
    }
    InvalidateRect(hwnd, NULL, TRUE);
}

static void fit_window_to_client(HWND hwnd, int win)
{
    RECT r = { 0, 0, S(CLIENT_W[win]), S(CLIENT_H[win]) };
    DWORD st = (DWORD)GetWindowLongPtrW(hwnd, GWL_STYLE), ex = (DWORD)GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    typedef BOOL (WINAPI *Adj_t)(LPRECT, DWORD, BOOL, DWORD, UINT);
    Adj_t adj = (Adj_t)GetProcAddress(GetModuleHandleW(L"user32.dll"), "AdjustWindowRectExForDpi");
    if (adj) adj(&r, st, FALSE, ex, g_dpi); else AdjustWindowRectEx(&r, st, FALSE, ex);
    SetWindowPos(hwnd, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

static void set_page(int p)
{
    g_page = p;
    set_state(ID_NAV_GRID, p == P_GRID);
    set_state(ID_NAV_RESIZE, p == P_RESIZE);
    for (int i = 0; i < NCTL; i++) {
        Ctl *c = &g_ctl[i];
        if (c->win == 0 && c->hwnd) ShowWindow(c->hwnd, visible(c) ? SW_SHOW : SW_HIDE);
    }
    InvalidateRect(g_main, NULL, FALSE);
}

/* ================================================================== lists */
static void refresh_screens(void)
{
    HWND cb = ctl(ID_SCREEN);
    int sel = (int)SendMessageW(cb, CB_GETCURSEL, 0, 0);
    if (sel < 0) sel = ini_int(L"screen", 0);
    load_monitors();
    SendMessageW(cb, CB_RESETCONTENT, 0, 0);
    for (int i = 0; i < g_nmons; i++) {
        wchar_t b[64];
        swprintf(b, 64, L"%d:  %d " TIMES L" %d%ls", i + 1, g_mons[i].bounds.w, g_mons[i].bounds.h,
                 g_mons[i].primary ? L"  (main)" : L"");
        SendMessageW(cb, CB_ADDSTRING, 0, (LPARAM)b);
    }
    if (sel >= g_nmons || sel < 0) sel = 0;
    SendMessageW(cb, CB_SETCURSEL, sel, 0);
}

static void refresh_apps(BOOL report)
{
    HWND cb = ctl(ID_APP);
    wchar_t cur[MAX_PATH], names[64][MAX_PATH];
    int counts[64], nn = 0;
    g_ncache = list_windows(g_cache, MAX_WINS);
    get_text(ID_APP, cur, MAX_PATH);
    SendMessageW(cb, CB_RESETCONTENT, 0, 0);
    for (int i = 0; i < g_ncache; i++) {
        int j;
        if (!g_cache[i].proc[0]) continue;
        for (j = 0; j < nn && lstrcmpiW(names[j], g_cache[i].proc); j++) {}
        if (j == nn) { if (nn == 64) continue; lstrcpyW(names[nn], g_cache[i].proc); counts[nn++] = 0; }
        counts[j]++;
    }
    for (int k = 0; k < nn; k++) {
        int best = -1;
        for (int j = 0; j < nn; j++) if (counts[j] > 0 && (best < 0 || counts[j] > counts[best])) best = j;
        if (best < 0) break;
        SendMessageW(cb, CB_ADDSTRING, 0, (LPARAM)names[best]);
        counts[best] = 0;
    }
    SetWindowTextW(cb, cur);
    recount();
    update_preview();
    if (report) {
        if (cur[0]) status(L"%d window%ls of %ls open.", g_app_count, g_app_count == 1 ? L"" : L"s", cur);
        else status(L"Pick an app, then a grid.");
    }
}

static void refresh_windows(HWND select)
{
    HWND cb = ctl(ID_WIN);
    int sel = (int)SendMessageW(cb, CB_GETCURSEL, 0, 0);
    HWND keep = select ? select : (sel >= 0 && sel < g_nwins ? g_wins[sel].hwnd : NULL);
    g_nwins = list_windows(g_wins, MAX_WINS);
    SendMessageW(cb, CB_RESETCONTENT, 0, 0);
    sel = -1;
    for (int i = 0; i < g_nwins; i++) {
        wchar_t b[400];
        swprintf(b, 400, L"%ls  -  %ls", g_wins[i].proc[0] ? g_wins[i].proc : L"?", g_wins[i].title);
        SendMessageW(cb, CB_ADDSTRING, 0, (LPARAM)b);
        if (g_wins[i].hwnd == keep) sel = i;
    }
    if (sel >= 0) SendMessageW(cb, CB_SETCURSEL, sel, 0);
}

static HWND selected_window(void)
{
    int sel = (int)SendMessageW(ctl(ID_WIN), CB_GETCURSEL, 0, 0);
    return (sel < 0 || sel >= g_nwins) ? NULL : g_wins[sel].hwnd;
}

static void fill_from_window(HWND h)
{
    Rc r;
    if (!h) return;
    if (!get_frame_rect(h, &r) && !get_rect(h, &r)) return;
    set_int(ID_W, r.w); set_int(ID_H, r.h); set_int(ID_X, r.x); set_int(ID_Y, r.y);
}

/* ================================================================== actions */
static BOOL center_in(Rc r, Rc a)
{
    double cx = r.x + r.w / 2.0, cy = r.y + r.h / 2.0;
    return cx >= a.x && cx < a.x + a.w && cy >= a.y && cy < a.y + a.h;
}

static void do_tile(BOOL only_app)
{
    wchar_t app[MAX_PATH];
    int n, m = 0, cols, rows, gap, scr, done = 0, failed = 0, ncell;
    const wchar_t *first_note = NULL;
    static Rc cells[64];
    BOOL borderless = checked(ID_BORDERLESS);

    save_settings();
    swap_cancel_sel();
    get_text(ID_APP, app, MAX_PATH);
    normalise_app(app);
    gap = get_int(ID_GAP, 0);
    if (gap < 0) gap = 0;
    load_monitors();
    scr = current_screen();
    Rc area = tile_area(scr);
    if (only_app && !app[0]) { status(L"Type or pick an app first, e.g. RobloxPlayerBeta.exe."); return; }

    n = list_windows(g_tmp, MAX_WINS);
    for (int i = 0; i < n; i++) {
        BOOL keep = only_app ? lstrcmpiW(g_tmp[i].proc, app) == 0 : center_in(g_tmp[i].rect, g_mons[scr].bounds);
        if (keep) g_tmp[m++] = g_tmp[i];
    }
    if (m == 0) {
        if (only_app) status(L"No windows of %ls are open.", app);
        else status(L"No app windows on screen %d.", scr + 1);
        return;
    }
    if (g_auto) best_grid(m, area, checked(ID_169), &cols, &rows);
    else { cols = g_cols; rows = g_rows; }
    ncell = cell_rects(area, cols, rows, gap, cells, 64);
    if (ncell == 0) { status(L"That gap is too big for a %d " TIMES L" %d grid on this screen.", cols, rows); return; }
    qsort(g_tmp, m, sizeof(WinInfo), pos_cmp);
    for (int i = 0; i < m && i < ncell; i++) {
        const wchar_t *note;
        if (force_resize(g_tmp[i].hwnd, cells[i].x, cells[i].y, cells[i].w, cells[i].h, borderless, TRUE, 0, &note)) done++;
        else { failed++; if (!first_note) first_note = note; }
    }
    {
        wchar_t msg[512];
        int left = m > ncell ? m - ncell : 0;
        int off = swprintf(msg, 512, L"Tiled %d window%ls in %d " TIMES L" %d (%d " TIMES L" %d each).", done + failed,
                           done + failed == 1 ? L"" : L"s", cols, rows, cells[0].w, cells[0].h);
        if (failed) off += swprintf(msg + off, 512 - off, L" %d didn't fit their cell: %ls.", failed,
                                    first_note && first_note[0] ? first_note : L"size refused");
        if (left) swprintf(msg + off, 512 - off, L" %d didn't fit; pick a bigger grid.", left);
        status(L"%ls", msg);
    }
    if (only_app) refresh_apps(FALSE);
}

static void do_borders_back(void)
{
    wchar_t app[MAX_PATH];
    int n, c = 0;
    get_text(ID_APP, app, MAX_PATH);
    normalise_app(app);
    if (!app[0]) { status(L"Pick an app first."); return; }
    n = list_windows(g_tmp, MAX_WINS);
    for (int i = 0; i < n; i++)
        if (lstrcmpiW(g_tmp[i].proc, app) == 0) { set_borderless(g_tmp[i].hwnd, FALSE); c++; }
    status(L"Gave title bars and borders back to %d window%ls of %ls.", c, c == 1 ? L"" : L"s", app);
}

static void do_apply(void)
{
    HWND h = selected_window();
    const wchar_t *note;
    int w = get_int(ID_W, 0), hh = get_int(ID_H, 0), x = get_int(ID_X, 0), y = get_int(ID_Y, 0);
    Rc r = { 0 };
    save_settings();
    if (!h || !IsWindow(h)) { status(L"Pick a window first (or press Ctrl+Alt+P over it)."); return; }
    if (w < 1 || hh < 1) { status(L"Width and height must be at least 1."); return; }
    BOOL ok = force_resize(h, x, y, w, hh, checked(ID_ONE_BORDERLESS), TRUE, 120, &note);
    if (!get_frame_rect(h, &r)) get_rect(h, &r);
    if (ok) status(L"Done: the window is now %d " TIMES L" %d at %d, %d.", r.w, r.h, r.x, r.y);
    else status(L"Asked for %d " TIMES L" %d, got %d " TIMES L" %d: %ls.", w, hh, r.w, r.h, note[0] ? note : L"size refused");
}

static HWND window_under_cursor(void)
{
    POINT pt;
    GetCursorPos(&pt);
    HWND h = WindowFromPoint(pt);
    return h ? GetAncestor(h, GA_ROOT) : NULL;
}
static BOOL is_ours_or_shell(HWND h)
{
    return !h || h == g_main || h == g_settings || h == GetDesktopWindow() || h == GetShellWindow();
}

static void do_pick(void)
{
    HWND h = window_under_cursor();
    wchar_t t[256];
    if (is_ours_or_shell(h)) { status(L"Point the mouse at a window, then press Ctrl+Alt+P."); return; }
    set_page(P_RESIZE);
    refresh_windows(h);
    fill_from_window(h);
    GetWindowTextW(h, t, 256);
    status(L"Picked \"%ls\". Set a size and press Apply size.", t[0] ? t : L"(untitled)");
}

static void do_scale(double f)
{
    HWND h = window_under_cursor();
    Rc r;
    const wchar_t *note;
    if (is_ours_or_shell(h)) return;
    if (!get_frame_rect(h, &r) && !get_rect(h, &r)) return;
    int nw = (int)lround(r.w * f), nh = (int)lround(r.h * f);
    if (nw < 50) nw = 50;
    if (nh < 30) nh = 30;
    force_resize(h, r.x, r.y, nw, nh, was_stripped(h), TRUE, 0, &note);
    if (!get_frame_rect(h, &r)) get_rect(h, &r);
    status(L"Window under the mouse is now %d " TIMES L" %d%ls%ls.", r.w, r.h, note[0] ? L": " : L"", note);
}

/* ================================================================== drag unlock */
static void drag_apply(void)
{
    POINT p;
    RECT d, now;
    const int MINW = 24, MINH = 16;
    if (!g_drag.active || !IsWindow(g_drag.h)) return;
    GetCursorPos(&p);
    int dx = p.x - g_drag.p0.x, dy = p.y - g_drag.p0.y, ht = g_drag.ht;
    d = g_drag.r0;
    if (ht == HTLEFT || ht == HTTOPLEFT || ht == HTBOTTOMLEFT) {
        d.left = g_drag.r0.left + dx;
        if (d.left > d.right - MINW) d.left = d.right - MINW;
    }
    if (ht == HTRIGHT || ht == HTTOPRIGHT || ht == HTBOTTOMRIGHT) {
        d.right = g_drag.r0.right + dx;
        if (d.right < d.left + MINW) d.right = d.left + MINW;
    }
    if (ht == HTTOP || ht == HTTOPLEFT || ht == HTTOPRIGHT) {
        d.top = g_drag.r0.top + dy;
        if (d.top > d.bottom - MINH) d.top = d.bottom - MINH;
    }
    if (ht == HTBOTTOM || ht == HTBOTTOMLEFT || ht == HTBOTTOMRIGHT) {
        d.bottom = g_drag.r0.bottom + dy;
        if (d.bottom < d.top + MINH) d.bottom = d.top + MINH;
    }
    g_drag.last = d;
    g_drag.have_last = TRUE;
    if (!GetWindowRect(g_drag.h, &now)) return;
    if (abs(now.left - d.left) <= 1 && abs(now.top - d.top) <= 1 &&
        abs(now.right - d.right) <= 1 && abs(now.bottom - d.bottom) <= 1) return;
    /* Windows clamped the drag: put the window where the mouse says, skipping the min-size check */
    g_drag.forced = TRUE;
    SetWindowPos(g_drag.h, NULL, d.left, d.top, d.right - d.left, d.bottom - d.top,
                 BASE_FLAGS | SWP_NOSENDCHANGING);
}

/* which part of the window the mouse is on (HTLEFT..HTBOTTOMRIGHT = a resize border); -1 if hung */
static int hit_test(HWND h, POINT p)
{
    DWORD_PTR res = 0;
    if (!SendMessageTimeoutW(h, WM_NCHITTEST, 0, MAKELPARAM((WORD)p.x, (WORD)p.y), SMTO_ABORTIFHUNG, 100, &res))
        return -1;
    return (int)(LRESULT)res;
}
static BOOL is_size_ht(int ht) { return ht >= HTLEFT && ht <= HTBOTTOMRIGHT; }

static void CALLBACK win_event(HWINEVENTHOOK hk, DWORD ev, HWND h, LONG obj, LONG child, DWORD thr, DWORD t)
{
    (void)hk; (void)child; (void)thr; (void)t;
    if (obj != OBJID_WINDOW || !h || is_ours_or_shell(h)) return;
    if (ev == EVENT_SYSTEM_MOVESIZESTART) {
        POINT p;
        GetCursorPos(&p);
        g_drag.active = FALSE;
        int ht = hit_test(h, p);
        if (!is_size_ht(ht)) return;   /* a move, not a resize (or hung) */
        GetWindowRect(h, &g_drag.r0);
        g_drag.p0 = p;
        g_drag.h = h;
        g_drag.ht = ht;
        g_drag.active = TRUE;
        g_drag.have_last = FALSE;
        g_drag.forced = FALSE;
        SetTimer(g_main, TIMER_DRAG, 15, NULL);
    } else if (ev == EVENT_SYSTEM_MOVESIZEEND && g_drag.active && h == g_drag.h) {
        KillTimer(g_main, TIMER_DRAG);
        drag_apply();
        g_drag.active = FALSE;
        SetTimer(g_main, TIMER_DRAG_FINAL, 80, NULL);   /* once more, after the app's WM_EXITSIZEMOVE */
    }
}

static void set_drag_unlock(BOOL on)
{
    if (on && !g_hook) {
        g_hook = SetWinEventHook(EVENT_SYSTEM_MOVESIZESTART, EVENT_SYSTEM_MOVESIZEEND, NULL, win_event, 0, 0,
                                 WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    } else if (!on && g_hook) {
        UnhookWinEvent(g_hook);
        g_hook = NULL;
        KillTimer(g_main, TIMER_DRAG);
        g_drag.active = FALSE;
    }
}

/* ================================================================== keep size */
#define MAX_KEEP 64
#define MAX_KEEP_PROCS 32
typedef struct {
    HWND h; RECT r;                     /* the size and place to keep (outer window rect) */
    BOOL minmax, moving, sizing;        /* seen minimized/maximized; title-bar drag; edge drag */
    DWORD enforce_until, adopt_until;   /* short windows after a restore / a drag */
    DWORD fix_t0; int fixes;            /* runaway guard: an app that fights back is let go */
} Keep;
static Keep g_keep[MAX_KEEP]; static int g_nkeep;
/* a title-bar drag we took over from Windows (its move loop re-applies the minimum every pixel) */
static struct { HWND h; POINT p0; RECT r0, home; BOOL active; } g_kmove;   /* home: its spot before the drag */
static struct { DWORD pid; HWINEVENTHOOK loc, mv; } g_kp[MAX_KEEP_PROCS]; static int g_nkp;
static Keep *swap_target_at(POINT p, HWND self);

static BOOL before(DWORD until) { return (LONG)(until - GetTickCount()) > 0; }
static BOOL same_size(const RECT *a, const RECT *b)
{
    return abs((a->right - a->left) - (b->right - b->left)) <= 2 && abs((a->bottom - a->top) - (b->bottom - b->top)) <= 2;
}
static Keep *keep_find(HWND h)
{
    for (int i = 0; i < g_nkeep; i++) if (g_keep[i].h == h) return &g_keep[i];
    return NULL;
}
static void keep_unhook(int i)
{
    if (g_kp[i].loc) UnhookWinEvent(g_kp[i].loc);
    if (g_kp[i].mv) UnhookWinEvent(g_kp[i].mv);
    g_kp[i] = g_kp[--g_nkp];
}
/* drop closed windows, and the hooks of processes that no longer own a kept window */
static void keep_prune(void)
{
    for (int i = g_nkeep - 1; i >= 0; i--) if (!IsWindow(g_keep[i].h)) g_keep[i] = g_keep[--g_nkeep];
    for (int j = g_nkp - 1; j >= 0; j--) {
        BOOL used = FALSE;
        for (int i = 0; i < g_nkeep && !used; i++) {
            DWORD pid = 0;
            GetWindowThreadProcessId(g_keep[i].h, &pid);
            used = pid == g_kp[j].pid;
        }
        if (!used) keep_unhook(j);
    }
}
static void keep_forget(Keep *k)
{
    if (g_kmove.active && g_kmove.h == k->h) { g_kmove.active = FALSE; KillTimer(g_main, TIMER_KEEP_MOVE); hint_hide(); }
    *k = g_keep[--g_nkeep];
    keep_prune();
}
static void keep_set(Keep *k, int x, int y, int w, int h)
{
    DWORD now = GetTickCount();
    if (!k->moving) {
        if (now - k->fix_t0 > 1000) { k->fix_t0 = now; k->fixes = 0; }
        if (++k->fixes > 20) { keep_forget(k); return; }   /* the app keeps resizing itself: stop */
    }
    k->r = (RECT){ x, y, x + w, y + h };
    SetWindowPos(k->h, NULL, x, y, w, h, BASE_FLAGS | SWP_NOSENDCHANGING | SWP_ASYNCWINDOWPOS);
}

/* End Windows' own move loop (WM_CANCELMODE releases its mouse capture) and move the window
 * ourselves with the mouse, at its kept size, until the button goes up. */
static void keep_take_move(Keep *k, const RECT *cur)
{
    int w = k->r.right - k->r.left, hh = k->r.bottom - k->r.top;
    if (g_kmove.active && g_kmove.h == k->h) return;
    swap_pick_cancel();
    g_kmove.home = k->r;
    g_kmove.h = k->h;
    GetCursorPos(&g_kmove.p0);
    g_kmove.r0 = (RECT){ cur->left, cur->top, cur->left + w, cur->top + hh };
    if (g_kmove.p0.x < g_kmove.r0.left || g_kmove.p0.x >= g_kmove.r0.right)   /* keep the mouse on the window */
        OffsetRect(&g_kmove.r0, g_kmove.p0.x - w / 2 - g_kmove.r0.left, 0);
    if (g_kmove.p0.y < g_kmove.r0.top || g_kmove.p0.y >= g_kmove.r0.bottom)
        OffsetRect(&g_kmove.r0, 0, g_kmove.p0.y - 10 - g_kmove.r0.top);
    g_kmove.active = TRUE;
    k->moving = TRUE;
    SendNotifyMessageW(k->h, WM_CANCELMODE, 0, 0);
    SetWindowPos(k->h, NULL, g_kmove.r0.left, g_kmove.r0.top, w, hh, BASE_FLAGS | SWP_NOSENDCHANGING | SWP_ASYNCWINDOWPOS);
    SetTimer(g_main, TIMER_KEEP_MOVE, 10, NULL);
}

static void keep_move_tick(void)
{
    POINT p;
    RECT now, d;
    Keep *k = g_kmove.active ? keep_find(g_kmove.h) : NULL, *t;
    int btn = GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON;
    if (!k || !IsWindow(g_kmove.h)) { g_kmove.active = FALSE; KillTimer(g_main, TIMER_KEEP_MOVE); hint_hide(); return; }
    GetCursorPos(&p);
    d = g_kmove.r0;
    OffsetRect(&d, p.x - g_kmove.p0.x, p.y - g_kmove.p0.y);
    if (GetWindowRect(g_kmove.h, &now) && !EqualRect(&now, &d))
        SetWindowPos(g_kmove.h, NULL, d.left, d.top, d.right - d.left, d.bottom - d.top,
                     BASE_FLAGS | SWP_NOSENDCHANGING | SWP_ASYNCWINDOWPOS);
    k->r = d;
    /* hovering another window App Resizer placed: offer to swap spots with it */
    t = (checked(ID_SWAP) && !(GetAsyncKeyState(VK_SHIFT) & 0x8000)) ? swap_target_at(p, g_kmove.h) : NULL;
    if (t) hint_show(g_kmove.h, &t->r, L"Drop to swap"); else hint_hide();
    if (!(GetAsyncKeyState(btn) & 0x8000)) {   /* dropped */
        g_kmove.active = FALSE;
        KillTimer(g_main, TIMER_KEEP_MOVE);
        hint_hide();
        k->moving = FALSE;
        k->enforce_until = GetTickCount() + 400;
        if (t) {
            RECT slot = t->r, home = g_kmove.home;
            HWND th = t->h;
            keep_set(k, slot.left, slot.top, slot.right - slot.left, slot.bottom - slot.top);
            if ((t = keep_find(th))) {   /* (keep_set may have reshuffled the list) */
                t->enforce_until = GetTickCount() + 400;
                keep_set(t, home.left, home.top, home.right - home.left, home.bottom - home.top);
            }
            status(L"Swapped spots. Hold Shift while dropping to just move a window.");
        }
    }
}

/* the window App Resizer placed that is under the mouse (topmost first), other than the one being dragged */
static Keep *swap_target_at(POINT p, HWND self)
{
    Keep *hit = NULL;
    int n = 0;
    for (int i = 0; i < g_nkeep; i++) {
        Keep *t = &g_keep[i];
        if (t->h != self && IsWindowVisible(t->h) && !IsIconic(t->h) && !IsZoomed(t->h) && PtInRect(&t->r, p)) { hit = t; n++; }
    }
    if (n < 2) return hit;
    for (HWND w = GetTopWindow(NULL); w; w = GetWindow(w, GW_HWNDNEXT)) {
        Keep *t = w == self ? NULL : keep_find(w);
        if (t && IsWindowVisible(w) && !IsIconic(w) && !IsZoomed(w) && PtInRect(&t->r, p)) return t;
    }
    return hit;
}

static void CALLBACK keep_event(HWINEVENTHOOK hk, DWORD ev, HWND h, LONG obj, LONG child, DWORD thr, DWORD t)
{
    (void)hk; (void)thr; (void)t;
    if (obj != OBJID_WINDOW || child != CHILDID_SELF || !h) return;
    Keep *k = keep_find(h);
    RECT cur;
    if (!k) return;
    if (!IsWindow(h)) { keep_forget(k); return; }
    if (ev == EVENT_SYSTEM_MOVESIZESTART) {
        POINT p;
        GetCursorPos(&p);
        if (is_size_ht(hit_test(h, p))) k->sizing = TRUE;
        else if (!IsZoomed(h) && !IsIconic(h) && GetWindowRect(h, &cur)) keep_take_move(k, &cur);
        else k->moving = TRUE;   /* dragging a maximized window: Windows restores it first */
        return;
    }
    if (ev == EVENT_SYSTEM_MOVESIZEEND) {
        if (g_kmove.active && g_kmove.h == h) return;   /* our cancel ended Windows' loop; we keep moving it */
        if (k->sizing) {   /* the user chose a new size: keep that (drag unlock may still fix it up) */
            k->sizing = FALSE;
            k->adopt_until = GetTickCount() + 400;
            if (GetWindowRect(h, &cur) && !IsIconic(h) && !IsZoomed(h)) k->r = cur;
        } else if (k->moving) {   /* the app may clamp once more on WM_EXITSIZEMOVE */
            k->moving = FALSE;
            k->enforce_until = GetTickCount() + 400;
            if (GetWindowRect(h, &cur) && !IsIconic(h) && !IsZoomed(h) && !same_size(&cur, &k->r))
                keep_set(k, cur.left, cur.top, k->r.right - k->r.left, k->r.bottom - k->r.top);
        }
        return;
    }
    /* EVENT_OBJECT_LOCATIONCHANGE */
    if (IsIconic(h) || IsZoomed(h)) { k->minmax = TRUE; return; }
    if (k->sizing || !GetWindowRect(h, &cur)) return;
    if (g_kmove.active && g_kmove.h == h) return;   /* keep_move_tick owns it */
    if (before(k->adopt_until)) { k->r = cur; return; }
    int w = k->r.right - k->r.left, hh = k->r.bottom - k->r.top;
    if (k->minmax) {   /* back from maximized or minimized: same size, same place as before */
        k->minmax = FALSE;
        k->enforce_until = GetTickCount() + 500;
        if (k->moving) { if (!same_size(&cur, &k->r)) keep_take_move(k, &cur); }
        else if (!EqualRect(&cur, &k->r)) keep_set(k, k->r.left, k->r.top, w, hh);
        return;
    }
    if (same_size(&cur, &k->r)) { k->r = cur; return; }   /* just moved */
    if (k->moving) keep_take_move(k, &cur);
    else if (before(k->enforce_until)) keep_set(k, cur.left, cur.top, w, hh);   /* Windows clamped it */
    else k->r = cur;   /* the app or the user changed it some other way (snap, full screen): follow */
}

static void keep_track(HWND h)
{
    Keep *k;
    DWORD pid = 0;
    RECT r;
    int j;
    if (is_ours_or_shell(h) || !GetWindowRect(h, &r) || IsIconic(h) || IsZoomed(h)) return;
    if (!(k = keep_find(h))) {
        if (g_nkeep == MAX_KEEP) keep_prune();
        if (g_nkeep == MAX_KEEP) { g_keep[0] = g_keep[--g_nkeep]; keep_prune(); }
        k = &g_keep[g_nkeep++];
    }
    *k = (Keep){ 0 };
    k->h = h;
    k->r = r;
    GetWindowThreadProcessId(h, &pid);
    for (j = 0; j < g_nkp && g_kp[j].pid != pid; j++) {}
    if (j == g_nkp && pid && g_nkp < MAX_KEEP_PROCS) {
        g_kp[j].pid = pid;
        g_kp[j].loc = SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE, NULL, keep_event,
                                      pid, 0, WINEVENT_OUTOFCONTEXT);
        g_kp[j].mv = SetWinEventHook(EVENT_SYSTEM_MOVESIZESTART, EVENT_SYSTEM_MOVESIZEEND, NULL, keep_event,
                                     pid, 0, WINEVENT_OUTOFCONTEXT);
        g_nkp++;
    }
}

static void keep_stop_all(void)
{
    g_kmove.active = FALSE;
    KillTimer(g_main, TIMER_KEEP_MOVE);
    hint_hide();
    while (g_nkp) keep_unhook(g_nkp - 1);
    g_nkeep = 0;
}

/* ================================================================== swap spots */
/* A see-through, click-through tint over the spot a window will go to. Shown only while needed. */
static HWND g_hint;
static RECT g_hint_r;
static wchar_t g_hint_text[32];
static HWND g_swap_first;   /* Ctrl+Alt+S: the window picked first */

static LRESULT CALLBACK hint_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_NCHITTEST: return HTTRANSPARENT;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        RECT r, in;
        HDC dc = BeginPaint(hwnd, &ps);
        HBRUSH fill = CreateSolidBrush(T.accent), edge = CreateSolidBrush(mix(T.accent, RGB(255, 255, 255), 0.55));
        int b = S(4);
        GetClientRect(hwnd, &r);
        FillRect(dc, &r, edge);
        in = r;
        InflateRect(&in, -b, -b);
        FillRect(dc, &in, fill);
        DeleteObject(fill);
        DeleteObject(edge);
        SetBkMode(dc, TRANSPARENT);
        text(dc, g_hint_text, r, g_font_title, RGB(255, 255, 255), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        EndPaint(hwnd, &ps);
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* below: the window the tint sits just under (the one being dragged); NULL = above everything */
static void hint_show(HWND below, const RECT *r, const wchar_t *label)
{
    if (!g_hint) {
        g_hint = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                 L"AppResizerHint", L"", WS_POPUP, 0, 0, 0, 0, NULL, NULL, g_inst, NULL);
        if (!g_hint) return;
        SetLayeredWindowAttributes(g_hint, 0, 120, LWA_ALPHA);
    }
    if (IsWindowVisible(g_hint) && EqualRect(&g_hint_r, r) && !lstrcmpW(g_hint_text, label)) return;
    g_hint_r = *r;
    lstrcpynW(g_hint_text, label, 32);
    InvalidateRect(g_hint, NULL, FALSE);
    SetWindowPos(g_hint, below ? below : HWND_TOPMOST, r->left, r->top, r->right - r->left, r->bottom - r->top,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

static void hint_hide(void)
{
    if (g_hint && IsWindowVisible(g_hint)) ShowWindow(g_hint, SW_HIDE);
}

static void swap_pick_cancel(void)
{
    if (!g_swap_first) return;
    g_swap_first = NULL;
    KillTimer(g_main, TIMER_SWAP_PICK);
    hint_hide();
}

/* put each window where the other one is, at the other one's size, and keep them there */
static void swap_windows(HWND a, HWND b)
{
    RECT ra, rb;
    HWND w[2] = { a, b };
    for (int i = 0; i < 2; i++) if (IsIconic(w[i]) || IsZoomed(w[i])) ShowWindow(w[i], SW_RESTORE);
    if (!GetWindowRect(a, &ra) || !GetWindowRect(b, &rb)) return;
    for (int i = 0; i < 2; i++) {
        RECT to = i ? ra : rb;
        Keep *k;
        keep_track(w[i]);
        if ((k = keep_find(w[i]))) { k->r = to; k->enforce_until = GetTickCount() + 500; }
        SetWindowPos(w[i], NULL, to.left, to.top, to.right - to.left, to.bottom - to.top,
                     BASE_FLAGS | SWP_NOSENDCHANGING | (IsHungAppWindow(w[i]) ? SWP_ASYNCWINDOWPOS : 0));
    }
}

/* Ctrl+Alt+S over one window, then over another: they swap. Works for any window, title bar or not. */
static void do_swap_hotkey(void)
{
    HWND h = window_under_cursor();
    RECT r;
    if (g_swap_first && !IsWindow(g_swap_first)) swap_pick_cancel();
    if (is_ours_or_shell(h) || !GetWindowRect(h, &r)) {
        swap_pick_cancel();
        status(L"Point the mouse at a window, then press Ctrl+Alt+S.");
        return;
    }
    if (!g_swap_first) {
        g_swap_first = h;
        hint_show(NULL, &r, L"Swap with...");
        SetTimer(g_main, TIMER_SWAP_PICK, 10000, NULL);
        status(L"Now point at the window to swap with and press Ctrl+Alt+S again.");
        return;
    }
    if (h == g_swap_first) { swap_pick_cancel(); status(L"Swap cancelled."); return; }
    {
        HWND first = g_swap_first;
        swap_pick_cancel();
        swap_windows(first, h);
        status(L"Swapped the two windows.");
    }
}

/* ================================================================== hotkeys, startup */
static void register_hotkeys(void)
{
    wchar_t missing[128] = L"";
    UINT mods = MOD_CONTROL | MOD_ALT | 0x4000 /*MOD_NOREPEAT*/;
    for (int i = HK_TILE; i <= HK_SWAP; i++) UnregisterHotKey(g_main, i);
    if (!g_hotkeys) return;
    if (!RegisterHotKey(g_main, HK_TILE, mods, 'T')) lstrcatW(missing, L" Ctrl+Alt+T");
    if (!RegisterHotKey(g_main, HK_PICK, mods, 'P')) lstrcatW(missing, L" Ctrl+Alt+P");
    if (!RegisterHotKey(g_main, HK_SHRINK, MOD_CONTROL | MOD_ALT, VK_DOWN)) lstrcatW(missing, L" Ctrl+Alt+Down");
    if (!RegisterHotKey(g_main, HK_GROW, MOD_CONTROL | MOD_ALT, VK_UP)) lstrcatW(missing, L" Ctrl+Alt+Up");
    if (!RegisterHotKey(g_main, HK_SWAP, mods, 'S')) lstrcatW(missing, L" Ctrl+Alt+S");
    if (missing[0]) status(L"Another app already uses%ls. The buttons still work.", missing);
}

static BOOL startup_enabled(void)
{
    return RegGetValueW(HKEY_CURRENT_USER, RUN_KEY, L"AppResizer", RRF_RT_REG_SZ, NULL, NULL, NULL) == ERROR_SUCCESS;
}
static void set_startup(BOOL on)
{
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS) return;
    if (on) {
        wchar_t exe[MAX_PATH], cmd[MAX_PATH + 32];
        GetModuleFileNameW(NULL, exe, MAX_PATH);
        swprintf(cmd, MAX_PATH + 32, L"\"%ls\" --minimized", exe);
        RegSetValueExW(k, L"AppResizer", 0, REG_SZ, (const BYTE *)cmd, (DWORD)((lstrlenW(cmd) + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(k, L"AppResizer");
    }
    RegCloseKey(k);
}

static void apply_topmost(void)
{
    SetWindowPos(g_main, g_topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

static void sync_settings_states(void)
{
    set_state(ID_TH_SYS, g_theme == 0);
    set_state(ID_TH_LIGHT, g_theme == 1);
    set_state(ID_TH_DARK, g_theme == 2);
    for (int i = 0; i < 6; i++) set_state(ID_ACC0 + i, g_accent == i);
    set_state(ID_TOPMOST, g_topmost);
    set_state(ID_CLOSE_MIN, g_close_min);
    set_state(ID_CLOSE_EXIT, !g_close_min);
    set_state(ID_STARTUP, startup_enabled());
    set_state(ID_HOTKEYS, g_hotkeys);
    set_state(ID_UPD_AUTO, ini_int(L"check_updates", 1));
}

static void open_settings(void)
{
    if (g_settings) { SetForegroundWindow(g_settings); return; }
    RECT mr;
    GetWindowRect(g_main, &mr);
    g_settings = CreateWindowExW(0, L"AppResizerSettings", L"App Resizer settings",
                                 WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
                                 mr.left + S(80), mr.top + S(60), 300, 300, g_main, NULL, g_inst, NULL);
    if (g_settings) { ShowWindow(g_settings, SW_SHOW); }
}

/* ================================================================== auto-update
 * One HTTPS request to the GitHub Releases API, on launch (if enabled) or when asked.
 * Never polls. A newer AppResizer.exe is downloaded next to the running one, its SHA-256 is
 * checked against the digest GitHub publishes, then the files are swapped (a running .exe can be
 * renamed) and the new version is started. */
typedef struct {
    BOOL manual, ok, newer;
    char tag[32], digest[96], err[160];
    wchar_t url[1024];
} UpdateInfo;

static char *http_get(const wchar_t *url, DWORD *out_len, char *err, int errcap)
{
    URL_COMPONENTS uc = { sizeof uc };
    wchar_t host[256], path[2048], extra[1024];
    HINTERNET s = NULL, c = NULL, r = NULL;
    char *buf = NULL;
    DWORD len = 0, cap = 0, code = 0, sz = sizeof code;
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 2048;
    uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = 1024;
    *out_len = 0;
    if (!WinHttpCrackUrl(url, 0, 0, &uc)) { snprintf(err, errcap, "bad address"); return NULL; }
    if (lstrlenW(path) + lstrlenW(extra) < 2048) lstrcatW(path, extra);
    s = WinHttpOpen(L"AppResizer-Updater/" APP_VERSION, 4 /*WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY*/, NULL, NULL, 0);
    if (!s) s = WinHttpOpen(L"AppResizer-Updater/" APP_VERSION, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, NULL, NULL, 0);
    if (!s) { snprintf(err, errcap, "no internet access (%lu)", GetLastError()); return NULL; }
    {
        DWORD prot = 0x00000A00; /* TLS 1.1 + 1.2, needed on Windows 7 */
        WinHttpSetOption(s, WINHTTP_OPTION_SECURE_PROTOCOLS, &prot, sizeof prot);
    }
    WinHttpSetTimeouts(s, 10000, 10000, 15000, 30000);
    c = WinHttpConnect(s, host, uc.nPort, 0);
    if (c) r = WinHttpOpenRequest(c, L"GET", path, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                  uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    if (!r || !WinHttpSendRequest(r, L"Accept: application/vnd.github+json, application/octet-stream\r\n",
                                  (DWORD)-1, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)
        || !WinHttpReceiveResponse(r, NULL)) {
        snprintf(err, errcap, "couldn't reach GitHub (error %lu)", GetLastError());
        goto done;
    }
    WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                        &code, &sz, WINHTTP_NO_HEADER_INDEX);
    if (code != 200) {
        snprintf(err, errcap, code == 404 ? "no release found (HTTP 404)" : "GitHub answered HTTP %lu", code);
        goto done;
    }
    for (;;) {
        DWORD avail = 0, got = 0;
        if (!WinHttpQueryDataAvailable(r, &avail)) { snprintf(err, errcap, "download interrupted"); free(buf); buf = NULL; goto done; }
        if (avail == 0) break;
        if (len + avail + 1 > cap) {
            cap = (len + avail + 1) * 2;
            if (cap > 64u * 1024 * 1024) { snprintf(err, errcap, "download too large"); free(buf); buf = NULL; goto done; }
            char *nb = realloc(buf, cap);
            if (!nb) { free(buf); buf = NULL; snprintf(err, errcap, "out of memory"); goto done; }
            buf = nb;
        }
        if (!WinHttpReadData(r, buf + len, avail, &got)) { snprintf(err, errcap, "download interrupted"); free(buf); buf = NULL; goto done; }
        len += got;
    }
    if (!buf) { buf = malloc(1); if (!buf) goto done; }
    buf[len] = 0;
    *out_len = len;
done:
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    if (s) WinHttpCloseHandle(s);
    return buf;
}

/* "key": "value" -> value; returns pointer after it, or NULL */
static const char *json_str(const char *from, const char *limit, const char *key, char *out, int cap)
{
    char pat[64];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char *p = strstr(from, pat);
    if (!p || (limit && p > limit)) return NULL;
    p += strlen(pat);
    while (*p == ' ' || *p == ':' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != '"') return NULL;
    p++;
    int n = 0;
    while (*p && *p != '"' && n < cap - 1) {
        if (*p == '\\' && p[1]) p++;
        out[n++] = *p++;
    }
    out[n] = 0;
    return p;
}

static void parse_ver(const char *s, int v[3])
{
    v[0] = v[1] = v[2] = 0;
    while (*s && (*s < '0' || *s > '9')) s++;
    sscanf(s, "%d.%d.%d", &v[0], &v[1], &v[2]);
}
static BOOL is_newer(const char *tag)
{
    int a[3], b[3];
    parse_ver(tag, a);
    parse_ver(APP_VERSION_A, b);
    for (int i = 0; i < 3; i++) if (a[i] != b[i]) return a[i] > b[i];
    return FALSE;
}

static DWORD WINAPI check_thread(LPVOID manual)
{
    UpdateInfo *u = calloc(1, sizeof *u);
    DWORD len;
    if (!u) return 0;
    u->manual = manual != NULL;
    char *json = http_get(UPDATE_API, &len, u->err, sizeof u->err);
    if (json) {
        char name[128], url[1024];
        if (!json_str(json, NULL, "tag_name", u->tag, sizeof u->tag)) {
            snprintf(u->err, sizeof u->err, "unexpected answer from GitHub");
        } else {
            u->ok = TRUE;
            u->newer = is_newer(u->tag);
            /* find the AppResizer.exe asset, then its digest and download URL */
            const char *p = json;
            while ((p = json_str(p, NULL, "name", name, sizeof name))) {
                if (_stricmp(name, "AppResizer.exe") == 0) {
                    const char *end = strstr(p, "\"browser_download_url\"");
                    if (json_str(p, NULL, "browser_download_url", url, sizeof url)) {
                        MultiByteToWideChar(CP_UTF8, 0, url, -1, u->url, 1024);
                        json_str(p, end, "digest", u->digest, sizeof u->digest);
                    }
                    break;
                }
            }
            if (u->newer && !u->url[0]) { u->newer = FALSE; snprintf(u->err, sizeof u->err, "the new release has no AppResizer.exe yet"); u->ok = FALSE; }
        }
        free(json);
    }
    if (!PostMessageW(g_main, WM_APP_UPDATE, 0, (LPARAM)u)) free(u);
    return 0;
}

static BOOL sha256_hex(const char *data, DWORD len, char out[65])
{
    BCRYPT_ALG_HANDLE alg = NULL;
    BCRYPT_HASH_HANDLE h = NULL;
    UCHAR dig[32];
    BOOL ok = FALSE;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) != 0) return FALSE;
    if (BCryptCreateHash(alg, &h, NULL, 0, NULL, 0, 0) == 0 &&
        BCryptHashData(h, (PUCHAR)data, len, 0) == 0 &&
        BCryptFinishHash(h, dig, 32, 0) == 0) {
        for (int i = 0; i < 32; i++) sprintf(out + i * 2, "%02x", dig[i]);
        ok = TRUE;
    }
    if (h) BCryptDestroyHash(h);
    BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

static DWORD WINAPI download_thread(LPVOID p)
{
    UpdateInfo *u = p;
    DWORD len;
    u->ok = FALSE;
    char *bin = http_get(u->url, &len, u->err, sizeof u->err);
    if (bin) {
        char hex[65];
        if (len < 20000 || bin[0] != 'M' || bin[1] != 'Z') {
            snprintf(u->err, sizeof u->err, "the download is not a Windows program");
        } else if (u->digest[0] && _strnicmp(u->digest, "sha256:", 7) == 0 &&
                   (!sha256_hex(bin, len, hex) || _stricmp(hex, u->digest + 7) != 0)) {
            snprintf(u->err, sizeof u->err, "the download is damaged (checksum mismatch)");
        } else {
            wchar_t tmp[MAX_PATH + 8];
            swprintf(tmp, MAX_PATH + 8, L"%ls.new", g_exe);
            HANDLE f = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
            DWORD wr = 0;
            if (f == INVALID_HANDLE_VALUE) {
                snprintf(u->err, sizeof u->err, "can't write next to AppResizer.exe (move it to a folder you own, e.g. Desktop)");
            } else {
                BOOL w = WriteFile(f, bin, len, &wr, NULL) && wr == len;
                CloseHandle(f);
                if (w) u->ok = TRUE;
                else { DeleteFileW(tmp); snprintf(u->err, sizeof u->err, "disk write failed"); }
            }
        }
        free(bin);
    }
    if (!PostMessageW(g_main, WM_APP_DOWNLOADED, 0, (LPARAM)u)) free(u);
    return 0;
}

static void upd_status(const wchar_t *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf(g_upd_status, 159, fmt, ap);
    g_upd_status[159] = 0;
    va_end(ap);
    if (g_settings) InvalidateRect(g_settings, NULL, FALSE);
}

static void start_update_check(BOOL manual)
{
    if (g_updating) return;
    g_updating = TRUE;
    upd_status(L"Checking GitHub for a newer version...");
    HANDLE t = CreateThread(NULL, 0, check_thread, manual ? (LPVOID)1 : NULL, 0, NULL);
    if (t) CloseHandle(t); else g_updating = FALSE;
}

static void on_update_info(UpdateInfo *u)
{
    wchar_t tag[32];
    MultiByteToWideChar(CP_UTF8, 0, u->tag, -1, tag, 32);
    g_updating = FALSE;
    if (!u->ok) {
        wchar_t e[160];
        MultiByteToWideChar(CP_UTF8, 0, u->err, -1, e, 160);
        upd_status(L"Couldn't check for updates: %ls.", e);
        if (u->manual) status(L"Couldn't check for updates: %ls.", e);
        free(u);
        return;
    }
    if (!u->newer) {
        upd_status(L"You have the latest version (%ls).", APP_VERSION);
        if (u->manual) status(L"App Resizer is up to date (version %ls).", APP_VERSION);
        free(u);
        return;
    }
    {
        wchar_t skipped[32];
        ini_get(L"skip_version", L"", skipped, 32);
        upd_status(L"Version %ls is available.", tag);
        if (!u->manual && lstrcmpiW(skipped, tag) == 0) {
            status(L"Version %ls is available: Settings > Check now to install it.", tag);
            free(u);
            return;
        }
    }
    wchar_t q[256];
    swprintf(q, 256, L"App Resizer %ls is available (you have %ls).\n\nUpdate now? It downloads from GitHub and restarts App Resizer in a few seconds.",
             tag, APP_VERSION);
    if (MessageBoxW(g_settings ? g_settings : g_main, q, L"Update available", MB_YESNO | MB_ICONINFORMATION) != IDYES) {
        ini_set(L"skip_version", tag);
        status(L"Update skipped. Settings > Check now installs it later.");
        free(u);
        return;
    }
    g_updating = TRUE;
    status(L"Downloading App Resizer %ls...", tag);
    upd_status(L"Downloading %ls...", tag);
    HANDLE t = CreateThread(NULL, 0, download_thread, u, 0, NULL);
    if (t) CloseHandle(t); else { g_updating = FALSE; free(u); }
}

static void on_downloaded(UpdateInfo *u)
{
    wchar_t tmp[MAX_PATH + 8], old[MAX_PATH + 8], tag[32];
    g_updating = FALSE;
    MultiByteToWideChar(CP_UTF8, 0, u->tag, -1, tag, 32);
    if (!u->ok) {
        wchar_t e[160];
        MultiByteToWideChar(CP_UTF8, 0, u->err, -1, e, 160);
        status(L"Update failed: %ls.", e);
        upd_status(L"Update failed: %ls.", e);
        free(u);
        return;
    }
    swprintf(tmp, MAX_PATH + 8, L"%ls.new", g_exe);
    swprintf(old, MAX_PATH + 8, L"%ls.old", g_exe);
    DeleteFileW(old);
    if (!MoveFileExW(g_exe, old, MOVEFILE_REPLACE_EXISTING)) {
        status(L"Update failed: couldn't replace AppResizer.exe (error %lu).", GetLastError());
        DeleteFileW(tmp);
        free(u);
        return;
    }
    if (!MoveFileExW(tmp, g_exe, MOVEFILE_REPLACE_EXISTING)) {
        MoveFileExW(old, g_exe, MOVEFILE_REPLACE_EXISTING);
        status(L"Update failed: couldn't put the new version in place (error %lu).", GetLastError());
        free(u);
        return;
    }
    ini_set(L"skip_version", L"");
    free(u);
    g_relaunch = TRUE;
    g_quitting = TRUE;
    if (g_settings) DestroyWindow(g_settings);
    SendMessageW(g_main, WM_CLOSE, 0, 0);
}

/* ================================================================== tray icon */
static void tray_set(BOOL on)
{
    NOTIFYICONDATAW nd = { sizeof nd };
    nd.hWnd = g_main;
    nd.uID = 1;
    if (!g_main) return;
    if (!on) {
        if (g_tray_on) Shell_NotifyIconW(NIM_DELETE, &nd);
        g_tray_on = FALSE;
        return;
    }
    nd.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
    nd.uCallbackMessage = WM_APP_TRAY;
    nd.hIcon = (HICON)LoadImageW(g_inst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                 GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    lstrcpynW(nd.szTip, APP_TITLE L" " APP_VERSION, 128);
    if (!g_tray_on) g_tray_on = Shell_NotifyIconW(NIM_ADD, &nd);
    else Shell_NotifyIconW(NIM_MODIFY, &nd);
    if (nd.hIcon) DestroyIcon(nd.hIcon);
}

static void show_main(void)
{
    if (IsIconic(g_main)) ShowWindow(g_main, SW_RESTORE);
    else ShowWindow(g_main, SW_SHOW);
    SetForegroundWindow(g_main);
}

static void tray_menu(void)
{
    POINT p;
    HMENU m = CreatePopupMenu();
    if (!m) return;
    AppendMenuW(m, MF_STRING, TRAY_OPEN, L"Open App Resizer");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, TRAY_EXIT, L"Exit");
    SetMenuDefaultItem(m, TRAY_OPEN, FALSE);
    GetCursorPos(&p);
    SetForegroundWindow(g_main);   /* so the menu closes when you click elsewhere */
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, p.x, p.y, 0, g_main, NULL);
    PostMessageW(g_main, WM_NULL, 0, 0);
    DestroyMenu(m);
    if (cmd == TRAY_OPEN) show_main();
    else if (cmd == TRAY_EXIT) {
        g_quitting = TRUE;
        if (g_settings) DestroyWindow(g_settings);
        SendMessageW(g_main, WM_CLOSE, 0, 0);
    }
}

/* ================================================================== commands */
static void on_command(int id, int code)
{
    {   /* our painted drop-down boxes follow their open and focus state */
        Ctl *cc = find_id(id);
        if (cc && cc->hwnd && (cc->kind == K_COMBO || cc->kind == K_COMBO_EDIT) &&
            (code == CBN_DROPDOWN || code == CBN_CLOSEUP || code == CBN_SELCHANGE || code == CBN_SETFOCUS || code == CBN_KILLFOCUS))
            InvalidateRect(cc->hwnd, NULL, FALSE);
    }
    Ctl *c = find_id(id);
    if (c && (c->kind == K_TOGGLE) && (code == BN_CLICKED || code == BN_DOUBLECLICKED)) set_state(id, !c->state);
    if (c && (c->kind >= K_BTN && c->kind <= K_SWATCH) && code != BN_CLICKED && code != BN_DOUBLECLICKED) return;

    switch (id) {
    case ID_NAV_GRID: set_page(P_GRID); save_settings(); break;
    case ID_NAV_RESIZE: set_page(P_RESIZE); save_settings(); break;
    case ID_SETTINGS_BTN: open_settings(); break;

    case ID_APP_REFRESH: refresh_screens(); refresh_apps(TRUE); break;
    case ID_APP:
        if (code == CBN_DROPDOWN) refresh_apps(FALSE);
        else if (code == CBN_SELCHANGE) {
            int i = (int)SendMessageW(ctl(ID_APP), CB_GETCURSEL, 0, 0);
            wchar_t b[MAX_PATH];
            if (i >= 0) { SendMessageW(ctl(ID_APP), CB_GETLBTEXT, i, (LPARAM)b); SetWindowTextW(ctl(ID_APP), b); }
            recount(); update_preview(); save_settings();
        } else if (code == CBN_EDITCHANGE) { recount(); update_preview(); }
        break;
    case ID_SCREEN: if (code == CBN_SELCHANGE) { update_preview(); save_settings(); } break;
    case ID_GAP: case ID_W: case ID_H: case ID_X: case ID_Y: case ID_CW: case ID_CH:
        if (code == EN_SETFOCUS || code == EN_KILLFOCUS) invalidate_ctl(id);
        if (id == ID_GAP && code == EN_CHANGE) update_preview();
        if ((id == ID_CW || id == ID_CH) && code == EN_CHANGE && !g_filling) {
            /* typing a size switches to Custom */
            g_size = SZ_CUSTOM;
            g_cw = get_int(ID_CW, 0); g_ch = get_int(ID_CH, 0);
            update_preview();
        }
        if ((id == ID_CW || id == ID_CH) && code == EN_KILLFOCUS) save_settings();
        break;
    case ID_SZ_FIT: case ID_SZ_SMALL: case ID_SZ_SMALLER: case ID_SZ_CUSTOM:
        g_size = id - ID_SZ_FIT;
        if (g_size == SZ_CUSTOM) {
            g_cw = get_int(ID_CW, 0); g_ch = get_int(ID_CH, 0);
            SetFocus(ctl(ID_CW));
            SendMessageW(ctl(ID_CW), EM_SETSEL, 0, -1);
        }
        update_preview(); save_settings();
        break;
    case ID_AUTO: g_auto = TRUE; update_preview(); save_settings(); break;
    case ID_BORDERLESS: case ID_ONE_BORDERLESS: save_settings(); break;
    case ID_SWAP:
        save_settings();
        status(checked(ID_SWAP) ? L"Drop a tiled window onto another one and they swap spots."
                                : L"Swapping by drag is off. Ctrl+Alt+S still swaps two windows.");
        break;
    case ID_TASKBAR: case ID_169: update_preview(); save_settings(); break;
    case ID_TILE_APP: do_tile(TRUE); break;
    case ID_TILE_ALL: do_tile(FALSE); break;
    case ID_BORDERS_BACK: do_borders_back(); break;

    case ID_WIN:
        if (code == CBN_SELCHANGE) fill_from_window(selected_window());
        else if (code == CBN_DROPDOWN) refresh_windows(NULL);
        break;
    case ID_WIN_REFRESH: refresh_windows(NULL); status(L"%d windows listed.", g_nwins); break;
    case ID_READ: fill_from_window(selected_window()); break;
    case ID_APPLY: do_apply(); break;
    case ID_ONE_BORDER_BACK: {
        HWND h = selected_window();
        if (h) { set_borderless(h, FALSE); status(L"Gave the title bar back."); }
        else status(L"Pick a window first.");
        break;
    }
    case ID_DRAG_UNLOCK:
        set_drag_unlock(checked(ID_DRAG_UNLOCK));
        save_settings();
        status(checked(ID_DRAG_UNLOCK) ? L"Drag unlock is on: drag any window's edge past its minimum size."
                                       : L"Drag unlock is off.");
        break;

    case ID_TH_SYS: case ID_TH_LIGHT: case ID_TH_DARK:
        g_theme = id - ID_TH_SYS; sync_settings_states(); apply_theme(); save_settings(); break;
    case ID_ACC0: case ID_ACC1: case ID_ACC2: case ID_ACC3: case ID_ACC4: case ID_ACC5:
        g_accent = id - ID_ACC0; sync_settings_states(); apply_theme(); save_settings(); break;
    case ID_TOPMOST: g_topmost = checked(ID_TOPMOST); apply_topmost(); save_settings(); break;
    case ID_CLOSE_MIN: case ID_CLOSE_EXIT:
        g_close_min = id == ID_CLOSE_MIN;
        set_state(ID_CLOSE_MIN, g_close_min);
        set_state(ID_CLOSE_EXIT, !g_close_min);
        tray_set(g_close_min);
        save_settings();
        break;
    case ID_QUIT:
        g_quitting = TRUE;
        if (g_settings) DestroyWindow(g_settings);
        SendMessageW(g_main, WM_CLOSE, 0, 0);
        break;
    case ID_STARTUP: set_startup(checked(ID_STARTUP)); set_state(ID_STARTUP, startup_enabled()); break;
    case ID_HOTKEYS: g_hotkeys = checked(ID_HOTKEYS); register_hotkeys(); save_settings(); break;
    case ID_UPD_AUTO: ini_set_int(L"check_updates", checked(ID_UPD_AUTO)); break;
    case ID_UPD_CHECK: start_update_check(TRUE); break;
    case ID_UPD_PAGE: ShellExecuteW(NULL, L"open", RELEASES_PAGE, NULL, NULL, SW_SHOWNORMAL); break;
    case ID_OPEN_FOLDER: {
        wchar_t dir[MAX_PATH];
        lstrcpyW(dir, g_ini);
        wchar_t *s = wcsrchr(dir, L'\\');
        if (s) *s = 0;
        ShellExecuteW(NULL, L"open", dir, NULL, NULL, SW_SHOWNORMAL);
        break;
    }
    case ID_DONE: case IDCANCEL:
        if (g_settings) DestroyWindow(g_settings);
        break;
    case IDOK: {
        HWND f = GetFocus();
        if (f == ctl(ID_W) || f == ctl(ID_H) || f == ctl(ID_X) || f == ctl(ID_Y) || f == ctl(ID_WIN)) do_apply();
        else if (g_page == P_GRID) do_tile(TRUE);
        break;
    }
    }
}

/* ================================================================== swap from the preview */
static int preview_hit(int x, int y)
{
    RECT c[64], r = srect(find_id(ID_PREVIEW));
    POINT p = { x, y };
    int n;
    if (g_page != P_GRID || g_hc > 0 || !PtInRect(&r, p)) return -1;
    n = preview_cells(r, c, NULL, NULL);
    for (int i = 0; i < n; i++) if (PtInRect(&c[i], p)) return i;
    return -1;
}

static void swap_cancel_sel(void)
{
    if (g_swap_sel < 0) return;
    g_swap_sel = -1;
    hint_hide();
}

/* first click picks the window in a spot, second click swaps it with the window in the other spot
 * (or moves it there if that spot is empty) */
static void preview_click(int i)
{
    Rc cells[64], area;
    int scr = current_screen(), gap = get_int(ID_GAP, 0), n;
    RECT wr;
    const wchar_t *note;
    BOOL borderless = checked(ID_BORDERLESS);
    if (gap < 0) gap = 0;
    load_monitors();
    area = tile_area(scr);
    n = cell_rects(area, g_pc, g_pr, gap, cells, 64);
    g_ncache = list_windows(g_cache, MAX_WINS);   /* where the windows are right now */
    recount();
    map_cells(cells, n);
    if (i >= n) return;
    if (g_swap_sel < 0) {
        if (!g_cell_h[i]) {
            status(g_any_placed ? L"Spot %d is empty. Click a spot that has a window." :
                                  L"Tile the windows first, then click two spots to swap them.", i + 1);
        } else {
            g_swap_sel = i;
            if (GetWindowRect(g_cell_h[i], &wr)) {
                wchar_t lbl[32];
                swprintf(lbl, 32, L"Window %d", i + 1);
                hint_show(NULL, &wr, lbl);
            }
            status(L"Window %d picked. Click the spot to swap it with.", i + 1);
        }
    } else if (i == g_swap_sel) {
        swap_cancel_sel();
        status(L"Swap cancelled.");
    } else {
        int from = g_swap_sel;
        HWND a = g_cell_h[from], b = g_cell_h[i];
        BOOL ok;
        swap_cancel_sel();
        swap_pick_cancel();
        ok = force_resize(a, cells[i].x, cells[i].y, cells[i].w, cells[i].h, borderless || was_stripped(a), TRUE, 0, &note);
        if (b) ok = force_resize(b, cells[from].x, cells[from].y, cells[from].w, cells[from].h, borderless || was_stripped(b), TRUE, 0, &note) && ok;
        if (b) status(ok ? L"Swapped windows %d and %d." : L"Swapped windows %d and %d, but one didn't fit its spot exactly.", from + 1, i + 1);
        else status(L"Moved window %d to spot %d.", from + 1, i + 1);
        g_ncache = list_windows(g_cache, MAX_WINS);
    }
    update_preview();
}

/* ================================================================== window procs */
static BOOL in_picker(int x, int y, int *col, int *row)
{
    Ctl *c = find_id(ID_PICKER);
    RECT r = srect(c);
    int cell = S(PICK_CELL) + S(PICK_GAP);
    if (g_page != P_GRID || x < r.left || y < r.top || x >= r.right || y >= r.bottom) return FALSE;
    *col = (x - r.left) / cell + 1;
    *row = (y - r.top) / cell + 1;
    if (*col > 8) *col = 8;
    if (*row > 6) *row = 6;
    return TRUE;
}

static LRESULT common_msg(HWND hwnd, int win, UINT msg, WPARAM wp, LPARAM lp, BOOL *handled)
{
    *handled = TRUE;
    switch (msg) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: paint_window(hwnd, win); return 0;
    case WM_DRAWITEM: draw_item((DRAWITEMSTRUCT *)lp); return TRUE;
    case WM_CTLCOLOREDIT: case WM_CTLCOLORLISTBOX: {
        HDC dc = (HDC)wp;
        SetTextColor(dc, T.text);
        SetBkColor(dc, T.edit);
        return (LRESULT)g_br_edit;
    }
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp;
        SetTextColor(dc, T.text);
        SetBkColor(dc, T.card);
        return (LRESULT)g_br_card;
    }
    case WM_COMMAND: on_command(LOWORD(wp), HIWORD(wp)); return 0;
    }
    *handled = FALSE;
    return 0;
}

static LRESULT CALLBACK settings_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    BOOL handled;
    LRESULT r = common_msg(hwnd, 1, msg, wp, lp, &handled);
    if (handled) return r;
    switch (msg) {
    case WM_CREATE:
        g_settings = hwnd;
        create_controls(hwnd, 1);
        layout(hwnd, 1);
        fit_window_to_client(hwnd, 1);
        sync_settings_states();
        theme_controls(hwnd);
        return 0;
    case WM_DPICHANGED: {
        RECT *rr = (RECT *)lp;
        layout(hwnd, 1);
        SetWindowPos(hwnd, NULL, rr->left, rr->top, rr->right - rr->left, rr->bottom - rr->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_CLOSE: DestroyWindow(hwnd); return 0;
    case WM_DESTROY:
        for (int i = 0; i < NCTL; i++) if (g_ctl[i].win == 1) g_ctl[i].hwnd = NULL;
        g_settings = NULL;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static LRESULT CALLBACK main_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    BOOL handled;
    LRESULT r = common_msg(hwnd, 0, msg, wp, lp, &handled);
    if (handled) return r;
    switch (msg) {
    case WM_CREATE:
        g_main = hwnd;
        if (pGetDpiForWindow) g_dpi = pGetDpiForWindow(hwnd);
        make_fonts();
        create_controls(hwnd, 0);
        load_settings();
        layout(hwnd, 0);
        fit_window_to_client(hwnd, 0);
        refresh_screens();
        refresh_apps(TRUE);
        refresh_windows(NULL);
        set_page(ini_int(L"page", P_GRID) == P_RESIZE ? P_RESIZE : P_GRID);
        theme_controls(hwnd);
        register_hotkeys();
        set_drag_unlock(checked(ID_DRAG_UNLOCK));
        apply_topmost();
        if (ini_int(L"check_updates", 1)) start_update_check(FALSE);
        return 0;
    case WM_DPICHANGED: {
        RECT *rr = (RECT *)lp;
        g_dpi = HIWORD(wp);
        make_fonts();
        layout(hwnd, 0);
        if (g_settings) layout(g_settings, 1);
        SetWindowPos(hwnd, NULL, rr->left, rr->top, rr->right - rr->left, rr->bottom - rr->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_SETTINGCHANGE:
        if (lp && lstrcmpW((const wchar_t *)lp, L"ImmersiveColorSet") == 0 && g_theme == 0) apply_theme();
        break;
    case WM_DISPLAYCHANGE:
        refresh_screens();
        update_preview();
        break;
    case WM_MOUSEMOVE: {
        int col, row, x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        if (in_picker(x, y, &col, &row)) {
            if (col != g_hc || row != g_hr) {
                TRACKMOUSEEVENT t = { sizeof t, TME_LEAVE, hwnd, 0 };
                TrackMouseEvent(&t);
                g_hc = col; g_hr = row;
                update_preview();
            }
        } else if (g_hc) { g_hc = g_hr = 0; update_preview(); }
        return 0;
    }
    case WM_MOUSELEAVE:
        if (g_hc) { g_hc = g_hr = 0; update_preview(); }
        return 0;
    case WM_LBUTTONDOWN: {
        int col, row, cell;
        if (hwnd == g_main && (cell = preview_hit(GET_X_LPARAM(lp), GET_Y_LPARAM(lp))) >= 0) {
            preview_click(cell);
        } else if (in_picker(GET_X_LPARAM(lp), GET_Y_LPARAM(lp), &col, &row)) {
            swap_cancel_sel();
            g_auto = FALSE; g_cols = col; g_rows = row;
            update_preview();
            save_settings();
            status(L"Grid set to %d " TIMES L" %d. Press Tile this app.", col, row);
        }
        return 0;
    }
    case WM_SETCURSOR: {
        POINT p;
        int col, row;
        GetCursorPos(&p);
        ScreenToClient(hwnd, &p);
        if (LOWORD(lp) == HTCLIENT && (in_picker(p.x, p.y, &col, &row) || (hwnd == g_main && preview_hit(p.x, p.y) >= 0))) {
            SetCursor(LoadCursorW(NULL, (LPCWSTR)IDC_HAND));
            return TRUE;
        }
        break;
    }
    case WM_APP_UPDATE: on_update_info((UpdateInfo *)lp); return 0;
    case WM_APP_DOWNLOADED: on_downloaded((UpdateInfo *)lp); return 0;
    case WM_APP_SETGRID:
        if (wp == 0 || lp == 0) g_auto = TRUE;
        else { g_auto = FALSE; g_cols = (int)wp; g_rows = (int)lp; }
        update_preview();
        return 0;
    case WM_ACTIVATE:   /* coming back to App Resizer: show where the windows are now */
        if (LOWORD(wp) != WA_INACTIVE && g_page == P_GRID) { g_ncache = list_windows(g_cache, MAX_WINS); recount(); update_preview(); }
        break;
    case WM_HOTKEY:
        switch ((int)wp) {
        case HK_TILE: do_tile(TRUE); break;
        case HK_PICK: do_pick(); break;
        case HK_SHRINK: do_scale(1.0 / 1.1); break;
        case HK_GROW: do_scale(1.1); break;
        case HK_SWAP: do_swap_hotkey(); break;
        }
        return 0;
    case WM_TIMER:
        if (wp == TIMER_DRAG) {
            int btn = GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON;
            if (GetAsyncKeyState(btn) & 0x8000) drag_apply();
        } else if (wp == TIMER_KEEP_MOVE) {
            keep_move_tick();
        } else if (wp == TIMER_SWAP_PICK) {
            swap_pick_cancel();
            status(L"Swap cancelled.");
        } else if (wp == TIMER_DRAG_FINAL) {
            KillTimer(hwnd, TIMER_DRAG_FINAL);
            if (g_drag.have_last && IsWindow(g_drag.h)) {
                RECT now, d = g_drag.last;
                if (GetWindowRect(g_drag.h, &now) && (abs(now.right - now.left - (d.right - d.left)) > 1 ||
                                                      abs(now.bottom - now.top - (d.bottom - d.top)) > 1))
                    SetWindowPos(g_drag.h, NULL, d.left, d.top, d.right - d.left, d.bottom - d.top, BASE_FLAGS | SWP_NOSENDCHANGING);
                if (g_drag.forced) keep_track(g_drag.h);   /* dragged below its minimum: keep that size */
            }
        }
        return 0;
    case WM_CLOSE: {
        RECT wr;
        /* close button hides to the tray icon; closing it from the taskbar while it is minimised still exits */
        if (g_close_min && !g_quitting && !IsIconic(hwnd)) {
            if (GetWindowRect(hwnd, &wr)) { ini_set_int(L"winx", wr.left); ini_set_int(L"winy", wr.top); }
            save_settings();
            if (g_settings) DestroyWindow(g_settings);
            tray_set(TRUE);
            ShowWindow(hwnd, SW_HIDE);
            return 0;
        }
        if (!IsIconic(hwnd) && GetWindowRect(hwnd, &wr)) { ini_set_int(L"winx", wr.left); ini_set_int(L"winy", wr.top); }
        save_settings();
        DestroyWindow(hwnd);
        return 0;
    }
    case WM_APP_TRAY:
        switch (LOWORD(lp)) {
        case WM_LBUTTONUP: case NIN_SELECT: case NIN_KEYSELECT: show_main(); break;
        case WM_RBUTTONUP: case WM_CONTEXTMENU: tray_menu(); break;
        }
        return 0;
    case WM_DESTROY:
        tray_set(FALSE);
        for (int i = HK_TILE; i <= HK_SWAP; i++) UnregisterHotKey(hwnd, i);
        set_drag_unlock(FALSE);
        keep_stop_all();
        PostQuitMessage(0);
        return 0;
    }
    if (msg == g_msg_taskbar_created && g_msg_taskbar_created) {   /* Explorer restarted: put the icon back */
        if (g_tray_on) { g_tray_on = FALSE; tray_set(TRUE); }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmd, int show)
{
    (void)prev;
    WNDCLASSEXW wc = { sizeof wc };
    INITCOMMONCONTROLSEX icc = { sizeof icc, ICC_STANDARD_CLASSES };
    MSG m;

    g_inst = inst;
    enable_dpi_awareness();

    HANDLE mutex = CreateMutexW(NULL, TRUE, L"AppResizer.SingleInstance");
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND other = FindWindowW(L"AppResizerMain", NULL);
        if (other) { ShowWindow(other, SW_RESTORE); SetForegroundWindow(other); }
        return 0;
    }
    BOOL start_min = cmd && wcsstr(cmd, L"--minimized");
    if (start_min) show = SW_SHOWMINNOACTIVE;
    GetModuleFileNameW(NULL, g_exe, MAX_PATH);
    {
        wchar_t old[MAX_PATH + 8];
        swprintf(old, MAX_PATH + 8, L"%ls.old", g_exe);
        for (int i = 0; i < 10 && GetFileAttributesW(old) != INVALID_FILE_ATTRIBUTES && !DeleteFileW(old); i++) Sleep(200);
    }
    swprintf(g_upd_title, 64, L"Updates  " DOT L"  you have version %ls", APP_VERSION);

    InitCommonControlsEx(&icc);
    {
        HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
        if (dwm) {
            pDwmGetWindowAttribute = (DwmGetWindowAttribute_t)GetProcAddress(dwm, "DwmGetWindowAttribute");
            pDwmSetWindowAttribute = (DwmSetWindowAttribute_t)GetProcAddress(dwm, "DwmSetWindowAttribute");
        }
        pGetDpiForWindow = (GetDpiForWindow_t)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
    }
    ini_path();
    g_theme = ini_int(L"theme", 0);
    g_accent = ini_int(L"accent", 0);
    g_topmost = ini_int(L"topmost", 0);
    g_close_min = ini_int(L"close_min", 1);
    g_hotkeys = ini_int(L"hotkeys", 1);
    apply_theme();

    wc.lpfnWndProc = main_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hbrBackground = NULL;
    wc.lpszClassName = L"AppResizerMain";
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                   GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    RegisterClassExW(&wc);
    wc.lpfnWndProc = settings_proc;
    wc.lpszClassName = L"AppResizerSettings";
    RegisterClassExW(&wc);
    wc.lpfnWndProc = hint_proc;
    wc.lpszClassName = L"AppResizerHint";
    wc.hIcon = wc.hIconSm = NULL;
    RegisterClassExW(&wc);

    int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
    {
        POINT p = { ini_int(L"winx", -32000), ini_int(L"winy", -32000) };
        POINT p2 = { p.x + 100, p.y + 20 };
        if (p.x != -32000 && MonitorFromPoint(p2, MONITOR_DEFAULTTONULL)) { x = p.x; y = p.y; }
    }
    HWND hwnd = CreateWindowExW(0, L"AppResizerMain", APP_TITLE L" " APP_VERSION,
                                WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN,
                                x, y, 560, 560, NULL, NULL, inst, NULL);
    if (!hwnd) return 1;
    g_msg_taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    if (g_close_min) tray_set(TRUE);
    if (start_min && g_close_min) show = SW_HIDE;   /* starting with Windows: just the tray icon */
    ShowWindow(hwnd, show);
    UpdateWindow(hwnd);
    if (cmd && wcsstr(cmd, L"--updated")) status(L"Updated to version %ls.", APP_VERSION);

    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        if (g_settings && (m.hwnd == g_settings || IsChild(g_settings, m.hwnd)) && IsDialogMessageW(g_settings, &m)) continue;
        if (IsDialogMessageW(hwnd, &m)) continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    if (mutex) CloseHandle(mutex);
    if (g_relaunch) {   /* start the freshly installed version */
        STARTUPINFOW si = { sizeof si };
        PROCESS_INFORMATION pi;
        wchar_t line[MAX_PATH + 32];
        swprintf(line, MAX_PATH + 32, L"\"%ls\" --updated", g_exe);
        if (CreateProcessW(g_exe, line, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
    }
    return (int)m.wParam;
}
