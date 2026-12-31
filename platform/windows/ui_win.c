// Redeye on Windows: the notification-area (tray) icon and its menu, the global shortcut, the
// settings window and the first-run walkthrough window. It shows state the core gives it and
// reports which control was used; what each choice does is decided in src/app.blood.
#include "redeye_win.h"

// A command hands a capture to the running app with WM_COPYDATA, and hears how it ended by one of its own events.
#define HAND_MARK 0x68654452
typedef struct { uint32_t action, pid; uint64_t ended[3]; } Hand;
enum { HAND_TAKEN = 1, HAND_BUSY = 2, HAND_TAKEN_UNHEARD = 3 };     // 0: an app of before 1.0.0

#include <math.h>
#include <stdio.h>

enum {
    ACT_AREA = 1, ACT_SCREEN = 2, ACT_COPY = 3, ACT_SAVE = 4, ACT_CHOOSE = 5,
    ACT_OPEN = 6, ACT_LOGIN = 7, ACT_PERMISSION = 8, ACT_QUIT = 9, ACT_GUIDE = 10, ACT_SETTINGS = 11,
    ACT_SHORTCUT = 12, ACT_REOPEN = 13, ACT_LAUNCHED = 14, ACT_ICON = 15,
    ACT_LOUPE = 17, ACT_AGENTS = 18, ACT_UPDATE_TICK = 19, ACT_UPDATE_NOW = 20, ACT_AUTO_UPDATE = 21,
    ACT_HISTORY_KEEP = 22, ACT_HISTORY = 23, ACT_SCROLL = 24, ACT_ASK_SCREEN = 27, ACT_CLEAR = 28,
};
enum { FLAG_MAGNIFIER = 1, FLAG_AGENTS_FREE = 2, FLAG_AUTO_UPDATE = 3, FLAG_HISTORY = 4 };
enum { ONB_BASE = 100, ONB_PRIMARY = 1, ONB_SECONDARY = 2, ONB_CLOSE = 3, ONB_TICK = 4, ONB_CHECK = 5 };

#define WM_TRAY (WM_APP + 1)
#define WM_SCROLL_ENDED (WM_APP + 6)
#define C_BG RGB(0x17, 0x19, 0x1C)
#define C_INK RGB(0x10, 0x11, 0x14)
#define C_LINE RGB(0x3A, 0x3E, 0x46)
#define C_TEXT RGB(0xD5, 0xD7, 0xDC)
#define C_MUTED RGB(0xA9, 0xAD, 0xB6)
#define C_RED RGB(0xFF, 0x5A, 0x5F)
#define C_REDFILL RGB(0xC7, 0x35, 0x3A)

// Actions the core has not taken yet, oldest first. What a preview's buttons do carries the number of
// the preview above the low byte.
static uint32_t g_pending[64];
static int g_pending_n;
static HWND g_msg;                 // hidden window that owns the tray icon and the shortcut
static NOTIFYICONDATAW g_nid;
static int g_tray;
static int g_icon_wanted = 1;     // the user can hide the tray icon in Settings
static int g_loupe_on = 1, g_agents_free;   // shown in Settings; the core owns them
static int g_auto_update = 1, g_history_on = 1;
static HANDLE g_once;              // held while this is the one Redeye of the session
enum { TIMER_UPDATE = 7, TIMER_TRAY = 8, TIMER_FILES = 9, TIMER_LAYOUT = 10, TIMER_CLEAR = 11 };
#ifndef THUMB_FILE_MS
#define THUMB_FILE_MS 60000        // how long the file of a dragged preview outlives it
#endif
static UINT clear_after(void);
static void thumb_sweep(void);
static void files_tick(void);
void rd_corner_clear(void);            // the last preview went a while ago
static int person_busy(void);
void redeye_relaunch(void);
static int g_restart_due;              // updated, but the person wanted something else first
static int thumb_current(uint32_t number);
static void thumbs_displays_changed(void);
static LRESULT tell_received(const COPYDATASTRUCT *c);
void rd_update_cleanup(void);
static wchar_t g_version[32];
static UINT g_taskbar_created;

static struct { int copy, save, login; wchar_t folder[MAX_PATH * 2]; } g_state;

// The global shortcut: a virtual key, RegisterHotKey modifier bits and the key's name.
static UINT g_hk_vk = '2', g_hk_mods = MOD_CONTROL | MOD_SHIFT;
static wchar_t g_hk_label[32] = L"2";
static int g_hk_on;
static int g_recording;            // the settings window is waiting for a new shortcut
static char g_hk_pending[96];      // what it recorded, in stored form ("ctrl+shift+2")

// "Ctrl+Shift+2"
static void shortcut_display(wchar_t *out, size_t cap) {
    out[0] = 0;
    if (g_hk_mods & MOD_WIN) wcsncat(out, L"Win+", cap - wcslen(out) - 1);
    if (g_hk_mods & MOD_CONTROL) wcsncat(out, T("Ctrl+"), cap - wcslen(out) - 1);     // "Strg+" on a German keyboard
    if (g_hk_mods & MOD_ALT) wcsncat(out, L"Alt+", cap - wcslen(out) - 1);
    if (g_hk_mods & MOD_SHIFT) wcsncat(out, T("Shift+"), cap - wcslen(out) - 1);
    wcsncat(out, g_hk_label, cap - wcslen(out) - 1);
}

// ---------------------------------------------------------------------------------------------
// The mark, drawn in code: two capture corners and a red dot (assets/mark.svg).
// ---------------------------------------------------------------------------------------------

static double seg_dist(double px, double py, double ax, double ay, double bx, double by) {
    double vx = bx - ax, vy = by - ay, wx = px - ax, wy = py - ay;
    double t = (vx * wx + vy * wy) / (vx * vx + vy * vy);
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    double dx = px - (ax + t * vx), dy = py - (ay + t * vy);
    return sqrt(dx * dx + dy * dy);
}

static double clamp01(double v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

// `tile`: draw the graphite rounded square behind the mark (the app icon). Without it the mark
// fills the icon (the tray). `ink`: stroke color (white on dark taskbars, graphite on light).
static HICON make_icon(int size, int tile, COLORREF ink) {
    BITMAPINFO bi = {0};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = size; bi.bmiHeader.biHeight = -size;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    uint8_t *px = NULL;
    HBITMAP color = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, (void **)&px, NULL, 0);
    if (!color) return NULL;
    // Mark coordinates are in a 96 unit box; the tile version insets it.
    double unit = tile ? size / 128.0 : size / 76.0;
    double off = tile ? 16.0 : -10.0;
    double half = tile ? 3.5 : 4.5, dot = 13.0;
    for (int y = 0; y < size; y++) {
        for (int x = 0; x < size; x++) {
            double ux = (x + 0.5) / unit - off, uy = (y + 0.5) / unit - off;
            double r = 0, g = 0, b = 0, a = 0;
            if (tile) {
                // Rounded square, radius 22 % of the side.
                double side = 128.0, rad = 28.0, qx = fabs(ux + off - side / 2) - (side / 2 - rad), qy = fabs(uy + off - side / 2) - (side / 2 - rad);
                double d = sqrt((qx > 0 ? qx : 0) * (qx > 0 ? qx : 0) + (qy > 0 ? qy : 0) * (qy > 0 ? qy : 0)) + fmin(fmax(qx, qy), 0) - rad;
                a = clamp01(0.5 - d * unit);
                r = 0x17; g = 0x19; b = 0x1C;
            }
            double d1 = fmin(seg_dist(ux, uy, 22, 44, 22, 22), seg_dist(ux, uy, 22, 22, 44, 22));
            double d2 = fmin(seg_dist(ux, uy, 74, 52, 74, 74), seg_dist(ux, uy, 74, 74, 52, 74));
            double ca = clamp01(0.5 - (fmin(d1, d2) - half) * unit);
            if (ca > 0) {
                r = r * (1 - ca) + GetRValue(ink) * ca; g = g * (1 - ca) + GetGValue(ink) * ca;
                b = b * (1 - ca) + GetBValue(ink) * ca; a = a + (1 - a) * ca;
            }
            double dd = sqrt((ux - 48) * (ux - 48) + (uy - 48) * (uy - 48)) - dot;
            double da = clamp01(0.5 - dd * unit);
            if (da > 0) {
                r = r * (1 - da) + 0xFF * da; g = g * (1 - da) + 0x5A * da; b = b * (1 - da) + 0x5F * da;
                a = a + (1 - a) * da;
            }
            uint8_t *p = px + ((size_t)y * size + x) * 4;      // premultiplied BGRA
            p[0] = (uint8_t)(b * a + 0.5); p[1] = (uint8_t)(g * a + 0.5); p[2] = (uint8_t)(r * a + 0.5);
            p[3] = (uint8_t)(a * 255 + 0.5);
        }
    }
    HBITMAP mask = CreateBitmap(size, size, 1, 1, NULL);
    ICONINFO ii = { TRUE, 0, 0, mask, color };
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(mask); DeleteObject(color);
    return icon;
}

static int taskbar_is_light(void) {
    DWORD v = 0, n = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"SystemUsesLightTheme", RRF_RT_REG_DWORD, NULL, &v, &n) != ERROR_SUCCESS) return 0;
    return v != 0;
}

// ---------------------------------------------------------------------------------------------
// The action queue
// ---------------------------------------------------------------------------------------------

// Queues an action for redeye_menu_event. With `only_if_idle`, drops it when one is waiting.
void redeye_post_action(uint32_t action, int32_t only_if_idle) {
    if (only_if_idle && g_pending_n) return;
    int shot = action == ACT_AREA || action == ACT_SCREEN || action == ACT_ASK_SCREEN || action == ACT_SCROLL || action == ACT_HISTORY;
    // The shortcut again while the screen is frozen for a pick: that pick is the answer to it.
    if (shot && rd_picking()) return;
    // Nor the same button of the same preview twice.
    for (int i = 0; (shot || action >> 8) && i < g_pending_n; i++) if (g_pending[i] == action) return;
    if (g_pending_n == (int)(sizeof(g_pending) / sizeof(g_pending[0]))) return;
    g_pending[g_pending_n++] = action;
    if (g_msg) PostMessageW(g_msg, WM_NULL, 0, 0);
}

// The command that handed a capture over and waits to hear how it ended: one at a time, as there is one
// capture at a time. It gave three events of its own (done, failed, canceled), which no other program can set.
enum { WAITER_NONE, WAITER_QUEUED, WAITER_DOING, WAITER_SCROLL };
static struct { int state; uint32_t action; HANDLE ended[3]; } g_waiter;
static int g_shooting;             // the core is at a capture, from menu_event to menu_event
typedef struct ScrollRun { HANDLE process, wait; int asked; struct ScrollRun *next; } ScrollRun;
static ScrollRun *g_scrolls;       // the scrolling captures the app started

static void waiter_end(int code) {
    if (g_waiter.state == WAITER_NONE) return;
    SetEvent(g_waiter.ended[code == 0 ? 0 : code == 3 ? 2 : 1]);
    for (int i = 0; i < 3; i++) CloseHandle(g_waiter.ended[i]);
    memset(&g_waiter, 0, sizeof(g_waiter));
}

// How the action that menu_event gave last ended. A scrolling capture is answered when its process ends.
void redeye_handoff_done(int32_t code) { if (g_waiter.state == WAITER_DOING) waiter_end(code); }

// In the app: a command asks for a capture. HAND_BUSY when another one is open.
static LRESULT hand_received(const COPYDATASTRUCT *c) {
    Hand h;
    if (c->cbData != sizeof(h) || !c->lpData) return 0;
    memcpy(&h, c->lpData, sizeof(h));
    if (h.action != ACT_AREA && h.action != ACT_SCROLL) return 0;
    int busy = g_shooting || g_scrolls || rd_picking() || g_waiter.state != WAITER_NONE;
    for (int i = 0; i < g_pending_n; i++)
        busy |= g_pending[i] == ACT_AREA || g_pending[i] == ACT_SCREEN || g_pending[i] == ACT_ASK_SCREEN || g_pending[i] == ACT_SCROLL;
    if (busy || g_pending_n == (int)(sizeof(g_pending) / sizeof(g_pending[0]))) return HAND_BUSY;
    HANDLE from = OpenProcess(PROCESS_DUP_HANDLE, FALSE, h.pid);
    int ok = from != NULL;
    for (int i = 0; i < 3 && ok; i++)
        ok = DuplicateHandle(from, (HANDLE)(ULONG_PTR)h.ended[i], GetCurrentProcess(), &g_waiter.ended[i], EVENT_MODIFY_STATE, FALSE, 0);
    if (from) CloseHandle(from);
    if (ok) { g_waiter.state = WAITER_QUEUED; g_waiter.action = h.action; }
    else {
        for (int i = 0; i < 3; i++) if (g_waiter.ended[i]) CloseHandle(g_waiter.ended[i]);
        memset(&g_waiter, 0, sizeof(g_waiter));
    }
    redeye_post_action(h.action, 0);
    return ok ? HAND_TAKEN : HAND_TAKEN_UNHEARD;       // a command run as administrator cannot be told
}

// ---------------------------------------------------------------------------------------------
// Panels: the settings window and the walkthrough share one dark window style.
// ---------------------------------------------------------------------------------------------

enum { PANEL_SETTINGS = 1, PANEL_ONBOARD = 2 };
enum { ID_PRIMARY = 201, ID_SECONDARY = 202, ID_CHECK = 203, ID_COPY = 211, ID_SAVE = 212, ID_CHOOSE = 213, ID_LOGIN = 214, ID_GUIDE = 215, ID_SHORTCUT = 216, ID_ICON = 217, ID_LOUPE = 218, ID_AGENTS = 219, ID_OPENDIR = 220, ID_UPDATE = 221, ID_HISTORY = 222 };

static HWND g_settings, g_onboard;
static HBRUSH g_bg_brush;
static HFONT g_f_title, g_f_body, g_f_ui, g_f_small, g_f_head;
static double g_s = 1.0;           // DPI scale of the panels
static HICON g_app_icon, g_mark_icon;
static double ag_scale_at(POINT p);

static struct {
    uint32_t index;
    wchar_t title[256], body[1536], primary[96], secondary[96], check[128];
    int check_on;
} g_card;

static int px(double v) { return (int)(v * g_s + 0.5); }

static void panel_fonts(double s) {
    if (g_f_ui && s == g_s) return;
    g_s = s;
    if (g_f_ui) { DeleteObject(g_f_title); DeleteObject(g_f_body); DeleteObject(g_f_ui); DeleteObject(g_f_small); DeleteObject(g_f_head); }
    g_f_title = CreateFontW(-px(26), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_f_head = CreateFontW(-px(20), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_f_body = CreateFontW(-px(15), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_f_ui = CreateFontW(-px(14), 0, 0, 0, FW_MEDIUM, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_f_small = CreateFontW(-px(12), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
}

static void fill(HDC dc, int x, int y, int w, int h, COLORREF c) {
    RECT r = { x, y, x + w, y + h };
    HBRUSH b = CreateSolidBrush(c);
    FillRect(dc, &r, b);
    DeleteObject(b);
}

static int text_width(HWND w, HFONT f, const wchar_t *t) {
    HDC dc = GetDC(w);
    HGDIOBJ old = SelectObject(dc, f);
    SIZE sz = {0};
    GetTextExtentPoint32W(dc, t, (int)wcslen(t), &sz);
    SelectObject(dc, old);
    ReleaseDC(w, dc);
    return sz.cx;
}

static HWND add_button(HWND parent, int id, const wchar_t *text) {
    HWND b = CreateWindowExW(0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                             0, 0, 10, 10, parent, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    SendMessageW(b, WM_SETFONT, (WPARAM)g_f_ui, TRUE);
    return b;
}

// A check box whose state is set by the core, never by the click itself.
// Check boxes are drawn here, the way the Mac and Linux builds draw theirs: a red box with a
// white tick when on, a dark one when off. The control itself stays a normal check box, so the
// keyboard, screen readers and CheckDlgButton work as usual.
static WNDPROC g_check_base;

static void draw_check(HWND b, HDC dc) {
    RECT r; GetClientRect(b, &r);
    fill(dc, 0, 0, r.right, r.bottom, C_BG);
    int on = SendMessageW(b, BM_GETCHECK, 0, 0) == BST_CHECKED;
    int box = px(18), y = (r.bottom - box) / 2;
    HBRUSH br = CreateSolidBrush(on ? C_REDFILL : RGB(0x1E, 0x20, 0x24));
    HPEN pen = CreatePen(PS_SOLID, 1, on ? C_REDFILL : C_LINE);
    HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pen);
    RoundRect(dc, 0, y, box, y + box, px(6), px(6));
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(br); DeleteObject(pen);
    if (on) {
        HPEN tick = CreatePen(PS_SOLID, px(2), RGB(255, 255, 255));
        HGDIOBJ o = SelectObject(dc, tick);
        POINT pts[3] = { { box * 26 / 100, y + box * 52 / 100 }, { box * 43 / 100, y + box * 69 / 100 }, { box * 75 / 100, y + box * 32 / 100 } };
        Polyline(dc, pts, 3);
        SelectObject(dc, o);
        DeleteObject(tick);
    }
    wchar_t t[200];
    GetWindowTextW(b, t, 200);
    RECT tr = { box + px(10), 0, r.right, r.bottom };
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, C_TEXT);
    HGDIOBJ of = SelectObject(dc, g_f_body);
    DrawTextW(dc, t, -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    if (GetFocus() == b && !(SendMessageW(b, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS)) {
        RECT m = tr;
        DrawTextW(dc, t, -1, &m, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_CALCRECT);
        RECT f = { tr.left - px(3), y - px(1), tr.left + (m.right - m.left) + px(3), y + box + px(1) };
        DrawFocusRect(dc, &f);
    }
    SelectObject(dc, of);
}

static LRESULT CALLBACK check_proc(HWND b, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(b, &ps);
        draw_check(b, dc);
        EndPaint(b, &ps);
        return 0;
    }
    case WM_PRINTCLIENT: draw_check(b, (HDC)wp); return 0;
    case BM_SETCHECK: case BM_SETSTATE: case WM_SETTEXT: case WM_ENABLE:
    case WM_SETFOCUS: case WM_KILLFOCUS: case WM_UPDATEUISTATE: case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_KEYDOWN: case WM_KEYUP: {
        // The system control would repaint itself in its own style: hold its drawing, then
        // draw ours once.
        SendMessageW(b, WM_SETREDRAW, FALSE, 0);
        LRESULT r = CallWindowProcW(g_check_base, b, msg, wp, lp);
        SendMessageW(b, WM_SETREDRAW, TRUE, 0);
        RedrawWindow(b, NULL, NULL, RDW_INVALIDATE | RDW_UPDATENOW);
        return r;
    }
    }
    return CallWindowProcW(g_check_base, b, msg, wp, lp);
}

static HWND add_check(HWND parent, int id, const wchar_t *text) {
    HWND b = CreateWindowExW(0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_CHECKBOX,
                             0, 0, 10, 10, parent, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    SetWindowTheme(b, L"", L"");
    SendMessageW(b, WM_SETFONT, (WPARAM)g_f_body, TRUE);
    g_check_base = (WNDPROC)SetWindowLongPtrW(b, GWLP_WNDPROC, (LONG_PTR)check_proc);
    return b;
}

// A tooltip for one control of a panel.
static void add_tip(HWND parent, HWND control, const wchar_t *text) {
    static HWND tips;
    static HWND owner;
    if (!tips || owner != parent || !IsWindow(tips)) {
        tips = CreateWindowExW(WS_EX_TOPMOST, L"tooltips_class32", NULL, WS_POPUP | 0x01 /* TTS_ALWAYSTIP */ | 0x02 /* TTS_NOPREFIX */,
                               CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, parent, NULL, GetModuleHandleW(NULL), NULL);
        owner = parent;
        if (tips) SendMessageW(tips, WM_USER + 24 /* TTM_SETMAXTIPWIDTH */, 0, 360);
    }
    if (!tips) return;
    struct { UINT size, flags; HWND wnd; UINT_PTR id; RECT rect; HINSTANCE inst; const wchar_t *text; LPARAM lp; void *reserved; } ti = {0};
    ti.size = sizeof(ti);
    ti.flags = 0x0001 /* TTF_IDISHWND */ | 0x0010 /* TTF_SUBCLASS */;
    ti.wnd = parent;
    ti.id = (UINT_PTR)control;
    ti.text = text;
    SendMessageW(tips, WM_USER + 50 /* TTM_ADDTOOLW */, 0, (LPARAM)&ti);
}

static void draw_button(const DRAWITEMSTRUCT *d, int main) {
    RECT r = d->rcItem;
    int down = (d->itemState & ODS_SELECTED) != 0;
    fill(d->hDC, r.left, r.top, r.right - r.left, r.bottom - r.top, C_BG);
    COLORREF face = main ? (down ? RGB(0xA9, 0x2B, 0x30) : C_REDFILL) : (down ? RGB(0x2A, 0x2D, 0x33) : RGB(0x1E, 0x20, 0x24));
    HBRUSH b = CreateSolidBrush(face);
    HPEN p = CreatePen(PS_SOLID, 1, main ? face : C_LINE);
    HGDIOBJ ob = SelectObject(d->hDC, b), op = SelectObject(d->hDC, p);
    RoundRect(d->hDC, r.left, r.top, r.right, r.bottom, px(10), px(10));
    SelectObject(d->hDC, ob); SelectObject(d->hDC, op);
    DeleteObject(b); DeleteObject(p);
    wchar_t t[96];
    GetWindowTextW(d->hwndItem, t, 96);
    SetBkMode(d->hDC, TRANSPARENT);
    SetTextColor(d->hDC, RGB(255, 255, 255));
    HGDIOBJ of = SelectObject(d->hDC, g_f_ui);
    DrawTextW(d->hDC, t, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(d->hDC, of);
    if (d->itemState & ODS_FOCUS) {
        RECT f = { r.left + 3, r.top + 3, r.right - 3, r.bottom - 3 };
        HPEN fp = CreatePen(PS_SOLID, 1, RGB(255, 255, 255));
        HGDIOBJ o1 = SelectObject(d->hDC, fp), o2 = SelectObject(d->hDC, GetStockObject(NULL_BRUSH));
        RoundRect(d->hDC, f.left, f.top, f.right, f.bottom, px(7), px(7));
        SelectObject(d->hDC, o1); SelectObject(d->hDC, o2);
        DeleteObject(fp);
    }
}

static void place(HWND parent, int id, int x, int y, int w, int h) {
    SetWindowPos(GetDlgItem(parent, id), NULL, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
}

// Sets a panel's client size (in pixels), keeping its top-left corner.
static void panel_resize(HWND w, int cw, int ch) {
    RECT c; GetClientRect(w, &c);
    if (c.right == cw && c.bottom == ch) return;
    RECT r = { 0, 0, cw, ch };
    AdjustWindowRectExForDpi(&r, (DWORD)GetWindowLongPtrW(w, GWL_STYLE), FALSE, (DWORD)GetWindowLongPtrW(w, GWL_EXSTYLE), (UINT)(g_s * 96 + 0.5));
    SetWindowPos(w, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

static int text_height(HWND w, HFONT f, const wchar_t *t, int width) {
    HDC dc = GetDC(w);
    HGDIOBJ old = SelectObject(dc, f);
    RECT r = { 0, 0, width, 0 };
    DrawTextW(dc, t, -1, &r, DT_WORDBREAK | DT_NOPREFIX | DT_CALCRECT);
    SelectObject(dc, old);
    ReleaseDC(w, dc);
    return r.bottom;
}

// The card's window is as tall as its words need in this language, and the check box moves to
// its own line above the buttons when the three do not fit side by side.
static void layout_onboard(HWND w) {
    RECT c; GetClientRect(w, &c);
    int m = px(44), bh = px(36), wide = c.right - 2 * m;
    int pw = text_width(w, g_f_ui, g_card.primary) + px(36);
    int sw = g_card.secondary[0] ? text_width(w, g_f_ui, g_card.secondary) + px(36) : 0;
    int cw = g_card.check[0] ? text_width(w, g_f_body, g_card.check) + px(34) : 0;
    int own_line = cw && cw + px(16) + sw + (sw ? px(10) : 0) + pw > wide;
    int text_bottom = px(126) + px(22) + text_height(w, g_f_title, g_card.title, wide) + px(14)
                      + text_height(w, g_f_body, g_card.body, wide);
    int need = text_bottom + px(28) + (own_line ? px(22) + px(14) : 0) + bh + px(32);
    if (need < px(460)) need = px(460);
    panel_resize(w, c.right, need);
    GetClientRect(w, &c);
    int by = c.bottom - px(32) - bh;
    place(w, ID_PRIMARY, c.right - m - pw, by, pw, bh);
    place(w, ID_SECONDARY, c.right - m - pw - px(10) - sw, by, sw, bh);
    if (own_line) place(w, ID_CHECK, m, by - px(14) - px(22), cw, px(22));
    else place(w, ID_CHECK, m, by + (bh - px(22)) / 2, cw, px(22));
}

// The settings window, top to bottom (unscaled): three sections with a hairline between them.
enum {
    SET_W = 480, SET_H = 600, SET_M = 32,
    SET_HEAD1 = 74, SET_SHORTCUT = 96, SET_LOUPE = 138, SET_AGENTS = 168, SET_LINE1 = 206,
    SET_HEAD2 = 220, SET_COPY = 244, SET_SAVE = 274, SET_FOLDER = 306, SET_HISTORY = 344, SET_LINE2 = 382,
    SET_HEAD3 = 396, SET_LOGIN = 420, SET_ICON = 450, SET_UPDATE = 480, SET_LINE3 = 518, SET_GUIDE = 536,
};

// The shortcut button holds the shortcut or the prompt to press a new one, whichever is wider.
static int shortcut_button_width(HWND w) {
    wchar_t keys[64];
    shortcut_display(keys, 64);
    int a = text_width(w, g_f_ui, keys) + px(28), b = text_width(w, g_f_ui, T("Press the new shortcut\u2026")) + px(28);
    int bw = a > b ? a : b;
    return bw < px(170) ? px(170) : bw;
}

static void layout_settings(HWND w) {
    RECT c; GetClientRect(w, &c);
    int m = px(SET_M);
    // As wide as the longest line needs in this language, never under SET_W.
    int need = px(SET_W);
    const int checks[] = { ID_LOUPE, ID_AGENTS, ID_COPY, ID_SAVE, ID_HISTORY, ID_LOGIN, ID_ICON, ID_UPDATE };
    for (size_t i = 0; i < sizeof(checks) / sizeof(checks[0]); i++) {
        wchar_t t[160];
        GetDlgItemTextW(w, checks[i], t, 160);
        int tw = text_width(w, g_f_body, t) + px(30) + 2 * m;
        if (tw > need) need = tw;
    }
    int sbw = shortcut_button_width(w);
    int row = text_width(w, g_f_body, T("Capture shortcut")) + px(20) + sbw + 2 * m;
    if (row > need) need = row;
    panel_resize(w, need, c.bottom);
    GetClientRect(w, &c);
    int wide = c.right - 2 * m;
    place(w, ID_SHORTCUT, c.right - m - sbw, px(SET_SHORTCUT), sbw, px(32));
    place(w, ID_LOUPE, m, px(SET_LOUPE), wide, px(24));
    place(w, ID_AGENTS, m, px(SET_AGENTS), wide, px(24));
    place(w, ID_COPY, m, px(SET_COPY), wide, px(24));
    place(w, ID_SAVE, m, px(SET_SAVE), wide, px(24));
    int ow = text_width(w, g_f_ui, T("Open")) + px(32), cw = text_width(w, g_f_ui, T("Choose\u2026")) + px(32);
    place(w, ID_OPENDIR, c.right - m - ow, px(SET_FOLDER), ow, px(32));
    place(w, ID_CHOOSE, c.right - m - ow - px(8) - cw, px(SET_FOLDER), cw, px(32));
    place(w, ID_HISTORY, m, px(SET_HISTORY), wide, px(24));
    place(w, ID_LOGIN, m, px(SET_LOGIN), wide, px(24));
    place(w, ID_ICON, m, px(SET_ICON), wide, px(24));
    place(w, ID_UPDATE, m, px(SET_UPDATE), wide, px(24));
    int gw = text_width(w, g_f_ui, T("Show Welcome Guide")) + px(32);
    place(w, ID_GUIDE, m, px(SET_GUIDE), gw, px(32));
}

static void paint_onboard(HWND w, HDC dc) {
    RECT c; GetClientRect(w, &c);
    fill(dc, 0, 0, c.right, c.bottom, C_BG);
    int m = px(44);
    if (g_mark_icon) DrawIconEx(dc, m, px(40), g_mark_icon, px(56), px(56), 0, NULL, DI_NORMAL);
    int sy = px(126);
    for (int i = 0; i < 3; i++) fill(dc, m + i * px(38), sy, px(32), px(3), (uint32_t)i == g_card.index ? C_RED : C_LINE);
    SetBkMode(dc, TRANSPARENT);
    wchar_t count[32];
    wsprintfW(count, T("%u of 3"), g_card.index + 1);
    HGDIOBJ old = SelectObject(dc, g_f_small);
    SetTextColor(dc, C_MUTED);
    TextOutW(dc, m + px(120), sy - px(7), count, (int)wcslen(count));
    RECT t = { m, sy + px(22), c.right - m, c.bottom };
    SelectObject(dc, g_f_title);
    SetTextColor(dc, RGB(255, 255, 255));
    int th = DrawTextW(dc, g_card.title, -1, &t, DT_WORDBREAK | DT_NOPREFIX);
    RECT b = { m, t.top + th + px(14), c.right - m, c.bottom };
    SelectObject(dc, g_f_body);
    SetTextColor(dc, C_TEXT);
    DrawTextW(dc, g_card.body, -1, &b, DT_WORDBREAK | DT_NOPREFIX);
    SelectObject(dc, old);
}

static void paint_settings(HWND w, HDC dc) {
    RECT c; GetClientRect(w, &c);
    fill(dc, 0, 0, c.right, c.bottom, C_BG);
    int m = px(SET_M);
    SetBkMode(dc, TRANSPARENT);
    HGDIOBJ old = SelectObject(dc, g_f_head);
    SetTextColor(dc, RGB(255, 255, 255));
    const wchar_t *title = T("Settings"), *h1 = T("Capture"), *h2 = T("After capture"), *h3 = T("System");
    TextOutW(dc, m, px(26), title, (int)wcslen(title));
    SelectObject(dc, g_f_small);
    SetTextColor(dc, C_MUTED);
    {   // which Redeye this is, top right
        wchar_t about[64];
        wsprintfW(about, L"Redeye %s", g_version);
        SIZE sz;
        GetTextExtentPoint32W(dc, about, (int)wcslen(about), &sz);
        TextOutW(dc, c.right - m - sz.cx, px(34), about, (int)wcslen(about));
    }
    TextOutW(dc, m, px(SET_HEAD1), h1, (int)wcslen(h1));
    TextOutW(dc, m, px(SET_HEAD2), h2, (int)wcslen(h2));
    TextOutW(dc, m, px(SET_HEAD3), h3, (int)wcslen(h3));
    const int lines[3] = { SET_LINE1, SET_LINE2, SET_LINE3 };
    for (int i = 0; i < 3; i++) fill(dc, m, px(lines[i]), c.right - 2 * m, 1, RGB(0x2A, 0x2D, 0x33));
    RECT n = { m, px(SET_SHORTCUT), c.right - m - shortcut_button_width(w) - px(10), px(SET_SHORTCUT) + px(32) };
    SelectObject(dc, g_f_body);
    SetTextColor(dc, RGB(255, 255, 255));
    DrawTextW(dc, T("Capture shortcut"), -1, &n, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    // The folder sits under "Also save a file every time", aligned with its label.
    int folder_buttons = text_width(w, g_f_ui, T("Open")) + text_width(w, g_f_ui, T("Choose\u2026")) + px(64) + px(8);
    RECT f = { m + px(20), px(SET_FOLDER), c.right - m - folder_buttons - px(12), px(SET_FOLDER) + px(32) };
    SelectObject(dc, g_f_small);
    SetTextColor(dc, C_MUTED);
    wchar_t path[MAX_PATH * 2];
    lstrcpynW(path, g_state.folder, MAX_PATH * 2);
    DrawTextW(dc, path, -1, &f, DT_SINGLELINE | DT_VCENTER | DT_PATH_ELLIPSIS | DT_NOPREFIX | DT_MODIFYSTRING);
    SelectObject(dc, old);
}

static void settings_refresh(void);

static LRESULT CALLBACK panel_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    int kind = (int)GetWindowLongPtrW(w, GWLP_USERDATA);
    switch (msg) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        if (kind == PANEL_ONBOARD) paint_onboard(w, dc); else paint_settings(w, dc);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_PRINTCLIENT:           // drawing into a picture (the snapshots for the docs)
        if (kind == PANEL_ONBOARD) paint_onboard(w, (HDC)wp); else paint_settings(w, (HDC)wp);
        return 0;
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORSTATIC:
        SetTextColor((HDC)wp, RGB(255, 255, 255));
        SetBkColor((HDC)wp, C_BG);
        return (LRESULT)g_bg_brush;
    case WM_DRAWITEM: {
        const DRAWITEMSTRUCT *d = (const DRAWITEMSTRUCT *)lp;
        draw_button(d, d->CtlID == ID_PRIMARY);
        return TRUE;
    }
    case WM_COMMAND:
        if (HIWORD(wp) != BN_CLICKED) break;
        switch (LOWORD(wp)) {
        case ID_PRIMARY: redeye_post_action(ONB_BASE + ONB_PRIMARY, 0); break;
        case ID_SECONDARY: redeye_post_action(ONB_BASE + ONB_SECONDARY, 0); break;
        case ID_CHECK: redeye_post_action(ONB_BASE + ONB_CHECK, 0); break;
        case ID_COPY: redeye_post_action(ACT_COPY, 0); break;
        case ID_SAVE: redeye_post_action(ACT_SAVE, 0); break;
        case ID_CHOOSE: redeye_post_action(ACT_CHOOSE, 0); break;
        case ID_LOGIN: redeye_post_action(ACT_LOGIN, 0); break;
        case ID_ICON: redeye_post_action(ACT_ICON, 0); break;
        case ID_LOUPE: redeye_post_action(ACT_LOUPE, 0); break;
        case ID_AGENTS: redeye_post_action(ACT_AGENTS, 0); break;
        case ID_HISTORY: redeye_post_action(ACT_HISTORY_KEEP, 0); break;
        case ID_UPDATE: redeye_post_action(ACT_AUTO_UPDATE, 0); break;
        case ID_OPENDIR: redeye_post_action(ACT_OPEN, 0); break;
        case ID_GUIDE: redeye_post_action(ACT_GUIDE, 0); break;
        case ID_SHORTCUT:
            g_recording = !g_recording;
            SetDlgItemTextW(w, ID_SHORTCUT, g_recording ? T("Press the new shortcut\u2026") : L"");
            if (!g_recording) settings_refresh();
            break;
        }
        return 0;
    case WM_TIMER:
        if (kind == PANEL_ONBOARD) redeye_post_action(ONB_BASE + ONB_TICK, 1);
        return 0;
    case WM_CLOSE:
        if (kind == PANEL_ONBOARD) redeye_post_action(ONB_BASE + ONB_CLOSE, 0);   // the core closes it
        else { DestroyWindow(w); }
        return 0;
    case WM_DPICHANGED: {          // moved to a display with another scale
        const RECT *to = (const RECT *)lp;
        panel_fonts(LOWORD(wp) / 96.0);
        SetWindowPos(w, NULL, to->left, to->top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        if (kind == PANEL_ONBOARD) { panel_resize(w, px(560), px(460)); layout_onboard(w); }
        else { panel_resize(w, px(SET_W), px(SET_H)); layout_settings(w); }
        RedrawWindow(w, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN);
        return 0;
    }
    case WM_DESTROY:
        if (w == g_settings) { g_settings = NULL; g_recording = 0; }
        if (w == g_onboard) g_onboard = NULL;
        return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

static HWND panel_create(int kind, const wchar_t *title, int cw, int ch) {
    rd_init();
    static int registered;
    POINT cur = {0, 0};
    GetCursorPos(&cur);
    panel_fonts(ag_scale_at(cur));       // the display it opens on, which may not be the main one
    if (!g_bg_brush) g_bg_brush = CreateSolidBrush(C_BG);
    // The icon embedded in redeye.exe (packaging/windows/redeye.ico), or the drawn one without it.
    if (!g_app_icon) g_app_icon = (HICON)LoadImageW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1), IMAGE_ICON, 48, 48, LR_DEFAULTCOLOR);
    if (!g_app_icon) g_app_icon = make_icon(48, 1, RGB(255, 255, 255));
    if (!g_mark_icon) g_mark_icon = make_icon(px(56) * 2, 0, RGB(255, 255, 255));
    if (!registered) {
        WNDCLASSW wc = {0};
        wc.lpfnWndProc = panel_proc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.lpszClassName = L"RedeyePanel";
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        wc.hIcon = g_app_icon;
        RegisterClassW(&wc);
        registered = 1;
    }
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT r = { 0, 0, px(cw), px(ch) };
    AdjustWindowRectExForDpi(&r, style, FALSE, 0, (UINT)(g_s * 96 + 0.5));
    int w = r.right - r.left, h = r.bottom - r.top;
    MONITORINFO mi = { sizeof(mi) };
    GetMonitorInfoW(MonitorFromPoint(cur, MONITOR_DEFAULTTOPRIMARY), &mi);
    int x = mi.rcWork.left + (mi.rcWork.right - mi.rcWork.left - w) / 2;
    int y = mi.rcWork.top + (mi.rcWork.bottom - mi.rcWork.top - h) / 2;
    HWND wnd = CreateWindowExW(0, L"RedeyePanel", title, style, x, y, w, h, NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (!wnd) return NULL;
    SetWindowLongPtrW(wnd, GWLP_USERDATA, kind);
    BOOL dark = TRUE;
    DwmSetWindowAttribute(wnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
    return wnd;
}

static void settings_refresh(void) {
    if (!g_settings) return;
    CheckDlgButton(g_settings, ID_COPY, g_state.copy ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_settings, ID_SAVE, g_state.save ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_settings, ID_LOGIN, g_state.login ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_settings, ID_ICON, g_icon_wanted ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_settings, ID_LOUPE, g_loupe_on ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_settings, ID_AGENTS, g_agents_free ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_settings, ID_UPDATE, g_auto_update ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_settings, ID_HISTORY, g_history_on ? BST_CHECKED : BST_UNCHECKED);
    if (!g_recording) {
        wchar_t t[64];
        shortcut_display(t, 64);
        SetDlgItemTextW(g_settings, ID_SHORTCUT, t);
        layout_settings(g_settings);       // a longer shortcut widens its button
    }
    InvalidateRect(g_settings, NULL, TRUE);
}

static int panel_snapshot(HWND w, const wchar_t *path);

static int ui_hidden(void) {
    wchar_t v[4];
    return GetEnvironmentVariableW(L"REDEYE_ONBOARD_HIDDEN", v, 4) != 0;
}

// REDEYE_SETTINGS_SNAPSHOT names a file: write the settings window to it.
static void settings_snapshot(void) {
    wchar_t path[MAX_PATH * 2];
    DWORD n = GetEnvironmentVariableW(L"REDEYE_SETTINGS_SNAPSHOT", path, MAX_PATH * 2);
    if (g_settings && n > 0 && n < MAX_PATH * 2) panel_snapshot(g_settings, path);
}

// Shows the settings window. 0 when it is showing.
int32_t redeye_settings_open(void) {
    if (!g_settings) {
        g_settings = panel_create(PANEL_SETTINGS, T("Redeye Settings"), SET_W, SET_H);
        if (!g_settings) return 1;
        add_button(g_settings, ID_SHORTCUT, L"");
        HWND loupe = add_check(g_settings, ID_LOUPE, T("Show the magnifier while picking"));
        HWND agents = add_check(g_settings, ID_AGENTS, T("Let agents capture without asking"));
        add_check(g_settings, ID_COPY, T("Copy to clipboard"));
        add_check(g_settings, ID_SAVE, T("Also save a file every time"));
        add_button(g_settings, ID_CHOOSE, T("Choose\u2026"));
        add_button(g_settings, ID_OPENDIR, T("Open"));
        HWND history = add_check(g_settings, ID_HISTORY, T("Keep the last 20 screenshots"));
        add_tip(g_settings, history, T("On this computer only, for Screenshot History. Turning it off deletes them."));
        add_check(g_settings, ID_LOGIN, T("Start Redeye when I sign in"));
        HWND icon = add_check(g_settings, ID_ICON, T("Show the Redeye icon by the clock"));
        HWND update = add_check(g_settings, ID_UPDATE, T("Update automatically"));
        add_button(g_settings, ID_GUIDE, T("Show Welcome Guide"));
        add_tip(g_settings, icon, T("When hidden, open Redeye again from your launcher to get back to Settings"));
        add_tip(g_settings, loupe, T("Off: only the crosshair pointer"));
        add_tip(g_settings, update, T("Off: only when you choose Check for Updates"));
        add_tip(g_settings, agents, T("Agent requests take the whole screen at once: no card, no picking. Still logged."));
        layout_settings(g_settings);
        settings_refresh();
    }
    if (!ui_hidden()) rd_bring_front(g_settings);
    settings_snapshot();
    return 0;
}

// Shows an on/off setting that has no other channel: 1 the magnifier, 2 agents without asking,
// 3 update automatically, 4 keep the last screenshots.
void redeye_settings_flag(uint32_t which, int32_t on) {
    if (which == FLAG_MAGNIFIER) g_loupe_on = on != 0;
    if (which == FLAG_AGENTS_FREE) g_agents_free = on != 0;
    if (which == FLAG_HISTORY) g_history_on = on != 0;
    if (which == FLAG_AUTO_UPDATE) g_auto_update = on != 0;
    settings_refresh();
}

void redeye_settings_close(void) {
    if (g_settings) DestroyWindow(g_settings);
}

// ---------------------------------------------------------------------------------------------
// The walkthrough
// ---------------------------------------------------------------------------------------------

// Replaces every `from` in `t` (which holds `cap` characters) with `to`.
static void wreplace(wchar_t *t, size_t cap, const wchar_t *from, const wchar_t *to) {
    size_t nf = wcslen(from), nt = wcslen(to);
    wchar_t *at = t;
    while ((at = wcsstr(at, from)) != NULL) {
        size_t rest = wcslen(at + nf);
        if ((size_t)(at - t) + nt + rest + 1 > cap) return;
        memmove(at + nt, at + nf, (rest + 1) * sizeof(wchar_t));
        memcpy(at, to, nt * sizeof(wchar_t));
        at += nt;
    }
}

// The core's cards are written for the Mac. Where Windows says it differently, the whole
// sentence has its own row in scripts/strings.py, with {keys} where the shortcut goes, so each
// language words it properly instead of having translated text patched.
static const char *windows_wording(const char *mac) {
    static const char *const map[][2] = {
        { "Press \u2318\u21E7" "2 anywhere. The screen freezes: drag an area, click a window, or press Space for the whole screen. The shot is on your clipboard at once.\n\nNo sign-in and no cloud: Redeye lives in the menu bar and your shots stay on this computer.",
          "Press {keys} anywhere. The screen freezes: drag an area, click a window, or press Space for the whole screen. The shot is on your clipboard at once.\n\nNo sign-in and no cloud: Redeye lives in the notification area, by the clock, and your shots stay on this computer." },
        { "\u2318\u21E7" "2 captures from anywhere. Esc or a right click cancels.\n\nThe menu bar item has the rest: where shots are saved, and whether they are copied.",
          "{keys} captures from anywhere. Esc or a right click cancels.\n\nThe Redeye icon by the clock has the rest: where shots are saved, and whether they are copied." },
        { "Start Redeye at login", "Start Redeye when I sign in" },
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) if (!strcmp(mac, map[i][0])) return map[i][1];
    return mac;
}

// Text from the core (English, UTF-8) as what this window shows: Windows wording, in the
// current language, with the shortcut filled in.
static void take(wchar_t *dst, size_t cap, const uint8_t *p, size_t len) {
    char english[2048];
    dst[0] = 0;
    if (len >= sizeof(english)) len = sizeof(english) - 1;
    memcpy(english, p, len);
    english[len] = 0;
    const char *t = redeye_tr(windows_wording(english));
    MultiByteToWideChar(CP_UTF8, 0, t, -1, dst, (int)cap - 1);
    dst[cap - 1] = 0;
    wchar_t keys[64];
    shortcut_display(keys, 64);
    wreplace(dst, cap, L"{keys}", keys);
}

// Opens the walkthrough window (the card is filled by redeye_onboard_show). 0 ok.
int32_t redeye_onboard_open(void) {
    if (!g_onboard) {
        g_onboard = panel_create(PANEL_ONBOARD, T("Welcome to Redeye"), 560, 460);
        if (!g_onboard) return 1;
        add_button(g_onboard, ID_PRIMARY, L"");
        add_button(g_onboard, ID_SECONDARY, L"");
        add_check(g_onboard, ID_CHECK, L"");
        SetTimer(g_onboard, 1, 1000, NULL);
    }
    char hidden[4];
    if (GetEnvironmentVariableA("REDEYE_ONBOARD_HIDDEN", hidden, sizeof(hidden)) == 0) rd_bring_front(g_onboard);
    return 0;
}

// Fills the card. Empty `secondary` or `check` hides that control.
void redeye_onboard_show(uint32_t index, const uint8_t *title, size_t title_len,
                         const uint8_t *body, size_t body_len,
                         const uint8_t *primary, size_t primary_len,
                         const uint8_t *secondary, size_t secondary_len,
                         const uint8_t *check, size_t check_len, int32_t check_on) {
    if (!g_onboard) return;
    g_card.index = index;
    take(g_card.title, 256, title, title_len);
    take(g_card.body, 1536, body, body_len);
    take(g_card.primary, 96, primary, primary_len);
    take(g_card.secondary, 96, secondary, secondary_len);
    take(g_card.check, 128, check, check_len);
    g_card.check_on = check_on;
    SetDlgItemTextW(g_onboard, ID_PRIMARY, g_card.primary);
    SetDlgItemTextW(g_onboard, ID_SECONDARY, g_card.secondary);
    SetDlgItemTextW(g_onboard, ID_CHECK, g_card.check);
    ShowWindow(GetDlgItem(g_onboard, ID_SECONDARY), secondary_len ? SW_SHOW : SW_HIDE);
    ShowWindow(GetDlgItem(g_onboard, ID_CHECK), check_len ? SW_SHOW : SW_HIDE);
    CheckDlgButton(g_onboard, ID_CHECK, check_on ? BST_CHECKED : BST_UNCHECKED);
    layout_onboard(g_onboard);
    InvalidateRect(g_onboard, NULL, TRUE);
}

void redeye_onboard_close(void) {
    if (g_onboard) { KillTimer(g_onboard, 1); DestroyWindow(g_onboard); }
}

int WINAPI GdiplusStartup(ULONG_PTR *token, const void *in, void *out);
int WINAPI GdipCreateBitmapFromHBITMAP(HBITMAP bmp, HPALETTE pal, void **out);
int WINAPI GdipSaveImageToFile(void *img, const wchar_t *path, const CLSID *encoder, const void *params);
int WINAPI GdipDisposeImage(void *img);

// Writes a panel (its client area, with its controls) to a PNG file, shown or not. 0 on success.
static int panel_snapshot(HWND w, const wchar_t *path) {
    static const CLSID png = { 0x557CF406, 0x1A04, 0x11D3, { 0x9A, 0x73, 0x00, 0x00, 0xF8, 0x1E, 0xF3, 0x2E } };
    static ULONG_PTR token;
    if (!token) {
        struct { UINT32 version; void *cb; BOOL a, b; } in = { 1, NULL, FALSE, FALSE };
        if (GdiplusStartup(&token, &in, NULL) != 0) { token = 0; return 1; }
    }
    // Print the whole window (frame included: without it Windows draws the controls shifted by
    // the frame's size), then keep the client area.
    RECT c, wr;
    GetClientRect(w, &c);
    GetWindowRect(w, &wr);
    POINT origin = { 0, 0 };
    ClientToScreen(w, &origin);
    int ww = wr.right - wr.left, wh = wr.bottom - wr.top, ox = origin.x - wr.left, oy = origin.y - wr.top;
    BITMAPINFO bi = {0};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL, *all_bits = NULL;
    bi.bmiHeader.biWidth = ww; bi.bmiHeader.biHeight = -wh;
    HBITMAP all = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &all_bits, NULL, 0);
    bi.bmiHeader.biWidth = c.right; bi.bmiHeader.biHeight = -c.bottom;
    HBITMAP bmp = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    HDC dc = CreateCompatibleDC(NULL), cut = CreateCompatibleDC(NULL);
    if (!all || !bmp || !dc || !cut) return 1;
    HGDIOBJ old = SelectObject(dc, all), old_cut = SelectObject(cut, bmp);
    SendMessageW(w, WM_PRINT, (WPARAM)dc, PRF_NONCLIENT | PRF_CLIENT | PRF_CHILDREN | PRF_ERASEBKGND);
    BitBlt(cut, 0, 0, c.right, c.bottom, dc, ox, oy, SRCCOPY);
    GdiFlush();
    // GDI leaves the alpha byte at zero; the picture is opaque.
    uint8_t *p = (uint8_t *)bits;
    for (size_t i = 0, n = (size_t)c.right * (size_t)c.bottom; i < n; i++) p[i * 4 + 3] = 255;
    SelectObject(dc, old); SelectObject(cut, old_cut);
    DeleteDC(dc); DeleteDC(cut);
    DeleteObject(all);
    void *img = NULL;
    int rc = 1;
    if (GdipCreateBitmapFromHBITMAP(bmp, NULL, &img) == 0 && img) {
        rc = GdipSaveImageToFile(img, path, &png, NULL) == 0 ? 0 : 1;
        GdipDisposeImage(img);
    }
    DeleteObject(bmp);
    return rc;
}

// The walkthrough card as a PNG (for the pictures in the docs). 0 on success.
int32_t redeye_onboard_snapshot(const uint8_t *path, size_t len) {
    if (!g_onboard) return 1;
    wchar_t *p = rd_wide(path, len);
    if (!p) return 1;
    for (wchar_t *c = p; *c; c++) if (*c == L'/') *c = L'\\';
    int rc = panel_snapshot(g_onboard, p);
    free(p);
    return rc;
}

// Windows asks no permission to capture the screen.
void redeye_open_privacy_settings(void) {}

// ---------------------------------------------------------------------------------------------
// The tray icon, its menu and the shortcut
// ---------------------------------------------------------------------------------------------

static void tray_add(void) {
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = g_msg;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
    g_nid.uCallbackMessage = WM_TRAY;
    if (g_nid.hIcon) DestroyIcon(g_nid.hIcon);
    int size = GetSystemMetrics(SM_CXSMICON);
    g_nid.hIcon = make_icon(size < 16 ? 16 : size, 0, taskbar_is_light() ? C_BG : RGB(255, 255, 255));
    lstrcpynW(g_nid.szTip, L"Redeye", 64);
    g_tray = Shell_NotifyIconW(NIM_ADD, &g_nid);
    g_nid.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &g_nid);
}

static void tray_remove(void) {
    if (g_tray) { Shell_NotifyIconW(NIM_DELETE, &g_nid); g_tray = 0; }
    if (g_msg) { UnregisterHotKey(g_msg, 1); g_hk_on = 0; }
}

static void tray_menu(void) {
    HMENU m = CreatePopupMenu();
    wchar_t keys[64], area[192];
    shortcut_display(keys, 64);
    if (g_hk_on) _snwprintf(area, 192, L"%ls\t%ls", T("Capture Area or Window"), keys);
    else _snwprintf(area, 192, L"%ls", T("Capture Area or Window"));
    area[191] = 0;
    AppendMenuW(m, MF_STRING, ACT_AREA, area);
    AppendMenuW(m, MF_STRING, ACT_SCREEN, T("Capture Whole Screen"));
    AppendMenuW(m, MF_STRING, ACT_SCROLL, T("Scrolling Capture"));
    AppendMenuW(m, MF_STRING, ACT_HISTORY, T("Screenshot History"));
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, ACT_OPEN, T("Open Folder"));
    AppendMenuW(m, MF_STRING, ACT_SETTINGS, T("Settings\u2026"));
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    wchar_t about[64];
    wsprintfW(about, L"Redeye %s", g_version);
    AppendMenuW(m, MF_STRING | MF_GRAYED, 0, about);
    AppendMenuW(m, MF_STRING, ACT_UPDATE_NOW, T("Check for Updates\u2026"));
    AppendMenuW(m, MF_STRING, ACT_QUIT, T("Quit Redeye"));
    POINT p; GetCursorPos(&p);
    SetForegroundWindow(g_msg);            // or the menu will not close when clicking elsewhere
    UINT pick = TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, p.x, p.y, 0, g_msg, NULL);
    PostMessageW(g_msg, WM_NULL, 0, 0);
    DestroyMenu(m);
    if (pick) redeye_post_action(pick, 0);
}

int32_t redeye_login_enabled(void);

// The previews stay off the screen until the scrolling capture ends, whichever way it does.
static void CALLBACK scroll_over(void *user, BOOLEAN timed_out) {
    (void)timed_out;
    PostMessageW(g_msg, WM_SCROLL_ENDED, 0, (LPARAM)user);
}

static void scroll_ended(ScrollRun *run) {
    // The message can come from anyone: only a run of ours that is over counts.
    ScrollRun **at = &g_scrolls;
    while (*at && *at != run) at = &(*at)->next;
    if (!*at || WaitForSingleObject(run->process, 0) != WAIT_OBJECT_0) return;
    *at = run->next;
    DWORD code = 1;
    GetExitCodeProcess(run->process, &code);
    if (run->asked) waiter_end((int)code);
    UnregisterWait(run->wait);
    CloseHandle(run->process);
    free(run);
    rd_scroll_running(0);
}

// Takes over the handle of a scrolling capture that was just started.
void rd_scroll_watch(HANDLE process) {
    ScrollRun *run = g_msg ? (ScrollRun *)calloc(1, sizeof(ScrollRun)) : NULL;
    if (run) {
        run->process = process;
        run->next = g_scrolls;
        g_scrolls = run;
        if (g_waiter.state == WAITER_DOING) { g_waiter.state = WAITER_SCROLL; run->asked = 1; }
        if (RegisterWaitForSingleObject(&run->wait, process, scroll_over, run, INFINITE, WT_EXECUTEONLYONCE)) return;
        g_scrolls = run->next;
        if (run->asked) waiter_end(1);
        free(run);
    }
    CloseHandle(process);
    rd_scroll_running(0);
}

static LRESULT CALLBACK msg_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_TRAY) {
        UINT ev = LOWORD(lp);
        if (ev == WM_CONTEXTMENU || ev == WM_RBUTTONUP) tray_menu();
        else if (ev == NIN_SELECT || ev == NIN_KEYSELECT || ev == WM_LBUTTONUP) tray_menu();
        return 0;
    }
    if (msg == WM_HOTKEY && wp == 1) { redeye_post_action(ACT_AREA, 0); return 0; }
    // From another Redeye: redeye_handoff, or a second start. Any program can post this, so it does only what
    // leaves the choice with the person (a pick, a preview, Settings), never a whole screen.
    if (msg == WM_APP + 2) {
        if (wp == ACT_SCREEN) redeye_post_action(ACT_ASK_SCREEN, 0);     // a command of before 1.0.0: a pick, where Space takes it all
        if (wp == ACT_AREA || wp == ACT_SCROLL || wp == ACT_REOPEN || wp == 26 /* ACT_SHOW */) redeye_post_action((uint32_t)wp, 0);
        return 0;
    }
    // Look for a new version shortly after starting, then every six hours. Only when idle: a
    // tick that arrives while something else is waiting is dropped and the next one tries again.
    if (msg == WM_TIMER && wp == TIMER_UPDATE) {
        // A restart would close the window the person is in: a minute later, then.
        SetTimer(w, TIMER_UPDATE, person_busy() ? 60000 : 6 * 3600 * 1000, NULL);
        if (!person_busy()) redeye_post_action(ACT_UPDATE_TICK, 1);
        return 0;
    }
    // Once things have settled: Windows says the same change several times.
    if (msg == WM_DISPLAYCHANGE || msg == WM_SETTINGCHANGE) SetTimer(w, TIMER_LAYOUT, 300, NULL);
    if (msg == WM_TIMER && wp == TIMER_LAYOUT) { KillTimer(w, TIMER_LAYOUT); thumbs_displays_changed(); return 0; }
    if (msg == WM_TIMER && wp == TIMER_FILES) { files_tick(); return 0; }
    if (msg == WM_TIMER && wp == TIMER_CLEAR) { KillTimer(w, TIMER_CLEAR); rd_corner_clear(); return 0; }
    if (msg == WM_SCROLL_ENDED) { scroll_ended((ScrollRun *)lp); return 0; }
    if (msg == WM_SETTINGCHANGE || (g_taskbar_created && msg == g_taskbar_created)) {
        // Explorer restarted or the theme changed: put the icon back in the right color.
        if (g_icon_wanted && (g_tray || msg == g_taskbar_created)) { if (g_tray) Shell_NotifyIconW(NIM_DELETE, &g_nid); tray_add(); }
        return 0;
    }
    // The taskbar was not there or did not answer (a slow sign-in): try again until it is.
    if (msg == WM_TIMER && wp == TIMER_TRAY) {
        if (g_icon_wanted && !g_tray) tray_add();
        if (g_tray || !g_icon_wanted) KillTimer(w, TIMER_TRAY);
        return 0;
    }
    if (msg == WM_COPYDATA) {
        const COPYDATASTRUCT *c = (const COPYDATASTRUCT *)lp;
        return c && c->dwData == HAND_MARK ? hand_received(c) : tell_received(c);
    }
    if (msg == WM_ENDSESSION) { if (wp) { tray_remove(); thumb_sweep(); } return 0; }      // 0: signing out was called off
    return DefWindowProcW(w, msg, wp, lp);
}

// A guess, since Windows does not say: Redeye is in the sign-in list and the desktop shell itself
// started less than two minutes ago.
static int started_at_sign_in(void) {
    if (!redeye_login_enabled()) return 0;
    DWORD pid = 0;
    HWND shell = GetShellWindow();
    if (!shell || !GetWindowThreadProcessId(shell, &pid) || !pid) return 0;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return 0;
    FILETIME made, a, b, c, now;
    int recent = 0;
    if (GetProcessTimes(p, &made, &a, &b, &c)) {
        GetSystemTimeAsFileTime(&now);
        ULONGLONG t0 = ((ULONGLONG)made.dwHighDateTime << 32) | made.dwLowDateTime;
        ULONGLONG t1 = ((ULONGLONG)now.dwHighDateTime << 32) | now.dwLowDateTime;
        recent = t1 >= t0 && (t1 - t0) < 120ULL * 10000000ULL;
    }
    CloseHandle(p);
    return recent;
}

// 1 so that opening redeye.exe with no arguments (a double click, the Start menu) starts the
// tray app, as opening the bundle does on macOS.
int32_t redeye_in_bundle(void) { return 1; }

// Settings > Apps shows the version the installer wrote. A copy that updated itself has moved on.
static void installed_version(void) {
    static const wchar_t *key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Redeye";
    wchar_t dir[MAX_PATH], at[MAX_PATH], shown[32] = L"";
    DWORD n = GetModuleFileNameW(NULL, dir, MAX_PATH), size = sizeof at, vs = sizeof shown;
    if (!n || n >= MAX_PATH || !g_version[0]) return;
    wchar_t *slash = wcsrchr(dir, L'\\');
    if (!slash) return;
    *slash = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, key, L"InstallLocation", RRF_RT_REG_SZ, NULL, at, &size) != ERROR_SUCCESS || lstrcmpiW(at, dir) != 0) return;
    RegGetValueW(HKEY_CURRENT_USER, key, L"DisplayVersion", RRF_RT_REG_SZ, NULL, shown, &vs);
    if (!wcscmp(shown, g_version)) return;
    RegSetKeyValueW(HKEY_CURRENT_USER, key, L"DisplayVersion", REG_SZ, g_version, (DWORD)((wcslen(g_version) + 1) * sizeof(wchar_t)));
}

// A copy put in place by install.ps1 opens redeye:// links. The installer registers them, but a copy
// from before links existed that updated itself has not run it since, so do it here when missing.
static void register_links(void) {
    installed_version();
    static const wchar_t *key = L"Software\\Classes\\redeye\\shell\\open\\command";
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key, 0, KEY_READ, &k) == ERROR_SUCCESS) { RegCloseKey(k); return; }
    wchar_t dir[MAX_PATH], at[MAX_PATH], cmd[MAX_PATH + 32];
    DWORD n = GetModuleFileNameW(NULL, dir, MAX_PATH), size = sizeof at;
    if (!n || n >= MAX_PATH) return;
    wchar_t *slash = wcsrchr(dir, L'\\');
    if (!slash) return;
    *slash = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Redeye",
                     L"InstallLocation", RRF_RT_REG_SZ, NULL, at, &size) != ERROR_SUCCESS || lstrcmpiW(at, dir) != 0) return;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, key, 0, NULL, 0, KEY_WRITE, NULL, &k, NULL) != ERROR_SUCCESS) return;
    wsprintfW(cmd, L"\"%s\\RedeyeApp.exe\" \"%%1\"", dir);
    RegSetValueExW(k, NULL, 0, REG_SZ, (const BYTE *)cmd, (DWORD)((lstrlenW(cmd) + 1) * sizeof(wchar_t)));
    RegCloseKey(k);
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\redeye", 0, KEY_WRITE, &k) != ERROR_SUCCESS) return;
    RegSetValueExW(k, NULL, 0, REG_SZ, (const BYTE *)L"URL:Redeye", sizeof L"URL:Redeye");
    RegSetValueExW(k, L"URL Protocol", 0, REG_SZ, (const BYTE *)L"", sizeof(wchar_t));
    RegCloseKey(k);
}

// Creates the tray icon. The shortcut is registered by redeye_shortcut_set. 0 ok, 1 failed.
int32_t redeye_menu_open(const uint8_t *version, size_t len) {
    rd_init();
    // Started by a double click, the console window is ours alone: let it go.
    DWORD pids[2];
    if (GetConsoleProcessList(pids, 2) == 1) FreeConsole();
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    // One Redeye per user session. Opening it again asks the running one to show Settings.
    g_once = CreateMutexW(NULL, FALSE, L"Local\\RedeyeApp");
    HANDLE once = g_once;
    if (once && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND other = FindWindowW(L"RedeyeTray", NULL);
        if (other) PostMessageW(other, WM_APP + 2, ACT_REOPEN, 0);
        ExitProcess(0);
    }

    wchar_t *v = rd_wide(version, len);
    if (v) { lstrcpynW(g_version, v, 32); free(v); }
    register_links();
    WNDCLASSW wc = {0};
    wc.lpfnWndProc = msg_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"RedeyeTray";
    RegisterClassW(&wc);
    // A real (never shown) top-level window, not a message-only one: it must receive the
    // "taskbar created" and theme broadcasts.
    g_msg = CreateWindowExW(WS_EX_TOOLWINDOW, L"RedeyeTray", L"Redeye", WS_POPUP, 0, 0, 0, 0, NULL, NULL, wc.hInstance, NULL);
    if (!g_msg) return 1;
    g_taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    tray_add();
    if (!g_tray) SetTimer(g_msg, TIMER_TRAY, 3000, NULL);
    atexit(tray_remove);
    atexit(thumb_sweep);
    thumb_sweep();
    rd_update_cleanup();
    {
        wchar_t t[4];
        SetTimer(g_msg, TIMER_UPDATE, GetEnvironmentVariableW(L"REDEYE_UPDATE_URL", t, 4) || GetLastError() != ERROR_ENVVAR_NOT_FOUND ? 5000 : 90000, NULL);
    }
    if (!started_at_sign_in()) redeye_post_action(ACT_LAUNCHED, 1);
    return 0;                              // without an icon the shortcut still works
}

// Shows or hides the tray icon. Hidden, Redeye is reached by its shortcut or by opening it again.
void redeye_menu_icon(int32_t show) {
    g_icon_wanted = show != 0;
    if (g_icon_wanted && !g_tray && g_msg) tray_add();
    if (!g_icon_wanted && g_tray) { Shell_NotifyIconW(NIM_DELETE, &g_nid); g_tray = 0; }
    settings_refresh();
}

static int hotkey_register(void) {
    if (!g_msg) return 0;
    UnregisterHotKey(g_msg, 1);
    g_hk_on = RegisterHotKey(g_msg, 1, g_hk_mods | MOD_NOREPEAT, g_hk_vk) != 0;
    return g_hk_on;
}

// Key names used in the settings file, the same on every system: "ctrl+shift+2", "ctrl+alt+s".
static const struct { const char *name; UINT vk; } KEY_NAMES[] = {
    { "space", VK_SPACE }, { "return", VK_RETURN }, { "enter", VK_RETURN }, { "tab", VK_TAB },
    { "delete", VK_BACK }, { "left", VK_LEFT }, { "right", VK_RIGHT }, { "up", VK_UP }, { "down", VK_DOWN },
    { "f1", VK_F1 }, { "f2", VK_F2 }, { "f3", VK_F3 }, { "f4", VK_F4 }, { "f5", VK_F5 }, { "f6", VK_F6 },
    { "f7", VK_F7 }, { "f8", VK_F8 }, { "f9", VK_F9 }, { "f10", VK_F10 }, { "f11", VK_F11 }, { "f12", VK_F12 },
};

// The virtual key for a key name, 0 when it is not one.
static UINT key_from_name(const char *name) {
    size_t n = strlen(name);
    if (n == 1) {
        char c = name[0];
        if (c >= 'a' && c <= 'z') return (UINT)(c - 'a' + 'A');
        if (c >= '0' && c <= '9') return (UINT)c;
        if (c > ' ' && c < 127) {              // punctuation: whichever key types it unshifted
            SHORT k = VkKeyScanW((wchar_t)c);
            if (k != -1 && (k >> 8) == 0) return (UINT)(k & 0xFF);
        }
        return 0;
    }
    for (size_t i = 0; i < sizeof(KEY_NAMES) / sizeof(KEY_NAMES[0]); i++) if (!strcmp(name, KEY_NAMES[i].name)) return KEY_NAMES[i].vk;
    return 0;
}

// The name of a virtual key, written to `out`; 0 when it has none we store.
static int key_name(UINT vk, char *out, size_t cap) {
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) {
        snprintf(out, cap, "%c", (vk >= 'A' && vk <= 'Z') ? (char)(vk - 'A' + 'a') : (char)vk);
        return 1;
    }
    for (size_t i = 0; i < sizeof(KEY_NAMES) / sizeof(KEY_NAMES[0]); i++) {
        if (KEY_NAMES[i].vk == vk) { snprintf(out, cap, "%s", KEY_NAMES[i].name); return 1; }
    }
    UINT ch = MapVirtualKeyW(vk, MAPVK_VK_TO_CHAR) & 0x7FFF;
    if (ch > ' ' && ch < 127 && ch != '+' && ch != '"' && ch != '\\') { snprintf(out, cap, "%c", (char)ch); return 1; }
    return 0;
}

// Registers the shortcut in `spec` (empty = the default, ctrl+shift+2): modifiers and one key
// name joined by "+". "cmd", "command" and "super" mean the Windows key here.
// 0 ok, 1 when the text is not a shortcut, has no modifier besides shift, or Windows refuses it
// (another program has it).
int32_t redeye_shortcut_set(const uint8_t *spec, size_t len) {
    UINT vk = '2', mods = MOD_CONTROL | MOD_SHIFT;
    char key[32] = "2";
    if (len > 0) {
        char text[96];
        if (len >= sizeof(text)) return 1;
        for (size_t i = 0; i < len; i++) text[i] = (char)((spec[i] >= 'A' && spec[i] <= 'Z') ? spec[i] - 'A' + 'a' : spec[i]);
        text[len] = 0;
        vk = 0; mods = 0; key[0] = 0;
        char *part = text;
        while (part) {
            // A "+" directly after a "+" (or alone) is the plus key itself, not a separator.
            char *plus = strchr(part[0] == '+' ? part + 1 : part, '+');
            if (plus) *plus = 0;
            if (!strcmp(part, "ctrl") || !strcmp(part, "control")) mods |= MOD_CONTROL;
            else if (!strcmp(part, "alt") || !strcmp(part, "opt") || !strcmp(part, "option")) mods |= MOD_ALT;
            else if (!strcmp(part, "shift")) mods |= MOD_SHIFT;
            else if (!strcmp(part, "cmd") || !strcmp(part, "command") || !strcmp(part, "super") || !strcmp(part, "win")) mods |= MOD_WIN;
            else {
                if (vk || !(vk = key_from_name(part)) || strlen(part) >= sizeof(key)) return 1;
                strcpy(key, part);
            }
            part = plus ? plus + 1 : NULL;
        }
        if (!vk || !(mods & (MOD_CONTROL | MOD_ALT | MOD_WIN))) return 1;
    }
    wchar_t label[32];
    if (!MultiByteToWideChar(CP_UTF8, 0, key, -1, label, 32)) return 1;
    if (label[0] >= L'a' && label[0] <= L'z') label[0] = (wchar_t)(label[0] - L'a' + L'A');   // "S", "Space", "F5"
    UINT old_vk = g_hk_vk, old_mods = g_hk_mods;
    wchar_t old_label[32];
    lstrcpynW(old_label, g_hk_label, 32);
    g_hk_vk = vk; g_hk_mods = mods; lstrcpynW(g_hk_label, label, 32);
    int ok = hotkey_register();
    if (!ok) { g_hk_vk = old_vk; g_hk_mods = old_mods; lstrcpynW(g_hk_label, old_label, 32); hotkey_register(); }
    g_recording = 0;
    settings_refresh();
    return ok ? 0 : 1;
}

// The shortcut the settings window just recorded, in stored form. Returns its length, 0 if none.
int64_t redeye_shortcut_take(uint8_t *out, size_t cap) {
    size_t n = strlen(g_hk_pending);
    if (n == 0 || n > cap) return 0;
    memcpy(out, g_hk_pending, n);
    g_hk_pending[0] = 0;
    return (int64_t)n;
}

// While the settings window is recording: turns the next key press into a stored shortcut.
// Returns 1 when the message was used.
static int record_key(const MSG *m) {
    if (m->message != WM_KEYDOWN && m->message != WM_SYSKEYDOWN) return 0;
    UINT vk = (UINT)m->wParam;
    if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU || vk == VK_LWIN || vk == VK_RWIN) return 1;
    if (vk == VK_ESCAPE) { g_recording = 0; settings_refresh(); return 1; }
    UINT mods = 0;
    if (GetKeyState(VK_CONTROL) & 0x8000) mods |= MOD_CONTROL;
    if (GetKeyState(VK_MENU) & 0x8000) mods |= MOD_ALT;
    if (GetKeyState(VK_SHIFT) & 0x8000) mods |= MOD_SHIFT;
    if ((GetKeyState(VK_LWIN) | GetKeyState(VK_RWIN)) & 0x8000) mods |= MOD_WIN;
    if (!(mods & (MOD_CONTROL | MOD_ALT | MOD_WIN))) return 1;      // needs Ctrl, Alt or Win
    char key[32];
    if (!key_name(vk, key, sizeof(key))) return 1;                  // a key we cannot name: keep waiting
    snprintf(g_hk_pending, sizeof(g_hk_pending), "%s%s%s%s%s",
             (mods & MOD_CONTROL) ? "ctrl+" : "", (mods & MOD_ALT) ? "alt+" : "",
             (mods & MOD_SHIFT) ? "shift+" : "", (mods & MOD_WIN) ? "super+" : "", key);
    g_recording = 0;
    redeye_post_action(ACT_SHORTCUT, 0);
    return 1;
}

// Keeps the current settings for the settings window. `allowed` is always 1 on Windows.
void redeye_menu_state(int32_t copy, int32_t save, int32_t login, int32_t allowed,
                       const uint8_t *folder, size_t len) {
    (void)allowed;
    g_state.copy = copy; g_state.save = save; g_state.login = login;
    wchar_t *f = rd_wide(folder, len);
    if (f) {
        for (wchar_t *c = f; *c; c++) if (*c == L'/') *c = L'\\';
        lstrcpynW(g_state.folder, f, MAX_PATH * 2);
        free(f);
    }
    settings_refresh();
    settings_snapshot();
}

static void handle_message(MSG *m) {
    HWND root = GetAncestor(m->hwnd, GA_ROOT);
    if (g_recording && root && root == g_settings && record_key(m)) return;
    if (root && (root == g_settings || root == g_onboard) && IsDialogMessageW(root, m)) return;
    TranslateMessage(m);
    DispatchMessageW(m);
}

// Blocks until a menu item, a window control or the shortcut is used; returns its action.
uint32_t redeye_menu_event(void) {
    redeye_handoff_done(1);                 // whoever has not been answered was not served
    g_shooting = 0;
    for (;;) {
        if (g_pending_n) {
            uint32_t a = g_pending[0];
            memmove(g_pending, g_pending + 1, (size_t)--g_pending_n * sizeof(g_pending[0]));
            if (a >> 8 && !thumb_current(a >> 8)) continue;      // that preview went away meanwhile
            g_shooting = a == ACT_AREA || a == ACT_SCREEN || a == ACT_ASK_SCREEN || a == ACT_SCROLL;
            if (g_waiter.state == WAITER_QUEUED && g_waiter.action == a) g_waiter.state = WAITER_DOING;
            return a & 0xFF;
        }
        MSG m;
        BOOL got = GetMessageW(&m, NULL, 0, 0);
        if (got <= 0) return ACT_QUIT;
        handle_message(&m);
    }
}

// Handles what has arrived. 1 when the person asked for something that is waiting now.
static int person_waits(void) {
    MSG m;
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
        if (m.message == WM_QUIT) { PostQuitMessage((int)m.wParam); return 1; }
        handle_message(&m);
    }
    for (int i = 0; i < g_pending_n; i++) if (g_pending[i] != ACT_UPDATE_TICK && g_pending[i] != ACT_CLEAR) return 1;
    return 0;
}

// A message from the core in the person's language.
static void message_words(const uint8_t *text, size_t len, wchar_t t[768]) {
    // The core speaks English: a whole message is looked up as it is; a capture report
    // ("640 x 400 px, copied, saved") and the messages that end in a reason or a path get their
    // fixed parts translated.
    char english[512];
    if (len >= sizeof(english)) len = sizeof(english) - 1;
    memcpy(english, text, len);
    english[len] = 0;
    const char *whole = redeye_tr(english);
    t[0] = 0;
    MultiByteToWideChar(CP_UTF8, 0, whole, -1, t, 767);
    t[767] = 0;
    if (whole == english) {
        wreplace(t, 768, L", copied", T(", copied"));
        wreplace(t, 768, L", saved", T(", saved"));
        const char *const heads[] = { "Capture failed", "Could not save to " };
        for (size_t i = 0; i < sizeof(heads) / sizeof(heads[0]); i++) {
            wchar_t head[64];
            MultiByteToWideChar(CP_UTF8, 0, heads[i], -1, head, 64);
            size_t n = wcslen(head);
            if (wcsncmp(t, head, n)) continue;
            const wchar_t *to = rd_tr(heads[i]);
            size_t nt = wcslen(to), rest = wcslen(t + n);
            if (nt + rest + 1 > 768) break;
            memmove(t + nt, t + n, (rest + 1) * sizeof(wchar_t));
            memcpy(t, to, nt * sizeof(wchar_t));
            break;
        }
    }
}

// `quiet`: drop it while the person is presenting or playing. 1 when Windows took it.
static int notify(const wchar_t *t, int quiet) {
    if (!g_tray) return 0;
    NOTIFYICONDATAW n = g_nid;
    n.uFlags = NIF_INFO | NIF_SHOWTIP;
    n.dwInfoFlags = NIIF_NONE | NIIF_NOSOUND | (quiet ? NIIF_RESPECT_QUIET_TIME : 0);
    lstrcpynW(n.szInfoTitle, L"Redeye", 64);
    lstrcpynW(n.szInfo, t, 256);
    return Shell_NotifyIconW(NIM_MODIFY, &n) != 0;
}

// Tells the user what just happened ("640 x 400 px, copied") with a notification from the icon.
void redeye_menu_flash(const uint8_t *text, size_t len) {
    wchar_t t[768];
    message_words(text, len, t);
    notify(t, 1);
}

// ---------------------------------------------------------------------------------------------
// A message from a command that has no console (scroll, history or mark-up started from the tray,
// a redeye:// link)
// ---------------------------------------------------------------------------------------------

#define TELL_MARK 0x6C654452           // so that only our own messages are taken

// In the running app: another Redeye process asks to say something with the tray icon.
static LRESULT tell_received(const COPYDATASTRUCT *c) {
    if (!c || c->dwData != TELL_MARK || !c->lpData || !c->cbData || c->cbData > 511) return 0;
    wchar_t t[768];
    message_words((const uint8_t *)c->lpData, c->cbData, t);
    return notify(t, 0);
}

static wchar_t g_note_text[768];
static int g_note_gone;
enum { NOTE_W = 340, NOTE_PAD = 16 };

static void note_paint(HWND w, HDC dc) {
    RECT c; GetClientRect(w, &c);
    fill(dc, 0, 0, c.right, c.bottom, C_LINE);
    fill(dc, 1, 1, c.right - 2, c.bottom - 2, C_BG);
    SetBkMode(dc, TRANSPARENT);
    HGDIOBJ old = SelectObject(dc, g_f_ui);
    SetTextColor(dc, RGB(255, 255, 255));
    fill(dc, px(NOTE_PAD), px(NOTE_PAD + 6), px(7), px(7), C_RED);
    TextOutW(dc, px(NOTE_PAD + 15), px(NOTE_PAD), L"Redeye", 6);
    RECT r = { px(NOTE_PAD), px(NOTE_PAD + 26), c.right - px(NOTE_PAD), c.bottom - px(NOTE_PAD) };
    SelectObject(dc, g_f_body);
    SetTextColor(dc, C_TEXT);
    DrawTextW(dc, g_note_text, -1, &r, DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL | DT_END_ELLIPSIS);
    SelectObject(dc, old);
}

static LRESULT CALLBACK note_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        note_paint(w, dc);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_PRINTCLIENT: note_paint(w, (HDC)wp); return 0;
    case WM_LBUTTONUP: case WM_CLOSE: g_note_gone = 1; return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

// A small window in the corner that goes away by itself or when clicked, and never takes the
// keyboard. Waits until it is gone, because the process ends right after.
static int note_show(void) {
    POINT cur = {0, 0};
    GetCursorPos(&cur);
    panel_fonts(ag_scale_at(cur));
    WNDCLASSW wc = {0};
    wc.lpfnWndProc = note_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"RedeyeNote";
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    RegisterClassW(&wc);
    MONITORINFO mi = { sizeof(mi) };
    GetMonitorInfoW(MonitorFromPoint(cur, MONITOR_DEFAULTTOPRIMARY), &mi);
    HDC dc = GetDC(NULL);
    HGDIOBJ old = SelectObject(dc, g_f_body);
    RECT r = { 0, 0, px(NOTE_W - 2 * NOTE_PAD), 0 };
    DrawTextW(dc, g_note_text, -1, &r, DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL | DT_CALCRECT);
    SelectObject(dc, old);
    ReleaseDC(NULL, dc);
    int w = px(NOTE_W), h = px(26 + 2 * NOTE_PAD) + (r.bottom < px(200) ? r.bottom : px(200));
    HWND n = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"RedeyeNote", L"Redeye", WS_POPUP,
                             mi.rcWork.right - w - px(16), mi.rcWork.bottom - h - px(16), w, h, NULL, NULL, wc.hInstance, NULL);
    if (!n) return 0;
    int round = 2;
    DwmSetWindowAttribute(n, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &round, sizeof(round));
    rd_show_quietly(n);
    g_note_gone = 0;
    for (ULONGLONG end = GetTickCount64() + 7000; !g_note_gone && GetTickCount64() < end; ) rd_pump(50);
    DestroyWindow(n);
    return 1;
}

// Shows a message to the person when nothing would show what this process prints. 1 when it did,
// 0 when there is a console, a pipe or a file to print to (or no way to show it).
int32_t redeye_tell(const uint8_t *text, size_t n) {
    if (GetConsoleWindow()) return 0;
    HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
    DWORD kind = err && err != INVALID_HANDLE_VALUE ? GetFileType(err) : FILE_TYPE_UNKNOWN;
    if (kind == FILE_TYPE_PIPE || kind == FILE_TYPE_DISK) return 0;
    if (!text || !n) return 1;
    rd_init();
    if (n > 511) n = 511;
    HWND app = FindWindowW(L"RedeyeTray", NULL);
    if (app && app != g_msg) {
        COPYDATASTRUCT c = { TELL_MARK, (DWORD)n, (void *)text };
        DWORD_PTR said = 0;
        if (SendMessageTimeoutW(app, WM_COPYDATA, 0, (LPARAM)&c, SMTO_ABORTIFHUNG, 1500, &said) && said) return 1;
    }
    message_words(text, n, g_note_text);
    if (g_msg && notify(g_note_text, 0)) return 1;
    if (ui_hidden()) return 1;
    return note_show();
}

// Lets the menu finish closing before a capture, so it is not in the shot.
void redeye_menu_settle(void) { rd_pump(250); }

// Asks for a folder. Writes its path (UTF-8) to `out` and returns its length; 0 when cancelled.
int64_t redeye_choose_folder(uint8_t *out, size_t cap) {
    rd_init();
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    IFileOpenDialog *d = NULL;
    if (FAILED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileOpenDialog, (void **)&d)) || !d) return 0;
    DWORD opts = 0;
    IFileOpenDialog_GetOptions(d, &opts);
    IFileOpenDialog_SetOptions(d, opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    IFileOpenDialog_SetTitle(d, T("Where should Redeye save screenshots?"));
    IFileOpenDialog_SetOkButtonLabel(d, T("Save Here"));
    // Owned by the settings window when it is open, so it opens in front of it; otherwise by a
    // window we bring forward first, because dialogs of a tray program open behind other windows.
    HWND owner = g_settings ? g_settings : g_msg;
    if (owner == g_msg && g_msg) SetForegroundWindow(g_msg);
    int64_t n = 0;
    if (SUCCEEDED(IFileOpenDialog_Show(d, owner))) {
        IShellItem *item = NULL;
        if (SUCCEEDED(IFileOpenDialog_GetResult(d, &item)) && item) {
            wchar_t *path = NULL;
            if (SUCCEEDED(IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &path)) && path) {
                int need = WideCharToMultiByte(CP_UTF8, 0, path, -1, NULL, 0, NULL, NULL) - 1;
                if (need > 0 && (size_t)need <= cap) {
                    WideCharToMultiByte(CP_UTF8, 0, path, -1, (char *)out, (int)cap, NULL, NULL);
                    n = need;
                }
                CoTaskMemFree(path);
            }
            IShellItem_Release(item);
        }
    }
    IFileOpenDialog_Release(d);
    return n;
}

void redeye_open_folder(const uint8_t *path, size_t len) {
    wchar_t *p = rd_wide(path, len);
    if (!p) return;
    for (wchar_t *c = p; *c; c++) if (*c == L'/') *c = L'\\';
    ShellExecuteW(NULL, L"open", p, NULL, NULL, SW_SHOWNORMAL);
    free(p);
}

// Start at sign-in is a value under the user's Run key: no installer, no administrator rights.
static const wchar_t *RUN_KEY = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

int32_t redeye_login_enabled(void) {
    DWORD n = 0;
    return RegGetValueW(HKEY_CURRENT_USER, RUN_KEY, L"Redeye", RRF_RT_REG_SZ, NULL, NULL, &n) == ERROR_SUCCESS ? 1 : 0;
}

// Turns start at sign-in on or off. 0 on success.
int32_t redeye_login_set(int32_t on) {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS) return 1;
    LONG rc;
    if (on) {
        wchar_t exe[MAX_PATH * 2], cmd[MAX_PATH * 2 + 8];
        DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH * 2);
        if (n == 0 || n >= MAX_PATH * 2) { RegCloseKey(k); return 1; }
        wsprintfW(cmd, L"\"%s\"", exe);
        rc = RegSetValueExW(k, L"Redeye", 0, REG_SZ, (const BYTE *)cmd, (DWORD)((wcslen(cmd) + 1) * sizeof(wchar_t)));
    } else {
        rc = RegDeleteValueW(k, L"Redeye");
        if (rc == ERROR_FILE_NOT_FOUND) rc = ERROR_SUCCESS;
    }
    RegCloseKey(k);
    return rc == ERROR_SUCCESS ? 0 : 1;
}

// Quits and starts Redeye again: the windowed program when it sits beside this one (after an
// update it is the new one), else this program. Returns when the person asked for something meanwhile:
// that comes first, and the restart follows once the corner is clear again.
void redeye_relaunch(void) {
    if (g_msg && person_waits()) {
        g_restart_due = 1;
        SetTimer(g_msg, TIMER_CLEAR, clear_after(), NULL);
        return;
    }
    wchar_t exe[MAX_PATH * 2], app[MAX_PATH * 2], cmd[MAX_PATH * 2 + 8];
    tray_remove();
    thumb_sweep();
    // Let go of the one-Redeye-per-session mark first, or the new one would see this one and quit.
    if (g_once) { CloseHandle(g_once); g_once = NULL; }
    if (g_msg) { DestroyWindow(g_msg); g_msg = NULL; }
    if (GetModuleFileNameW(NULL, exe, MAX_PATH * 2)) {
        lstrcpynW(app, exe, MAX_PATH * 2);
        wchar_t *slash = wcsrchr(app, L'\\');
        if (slash) {
            lstrcpyW(slash + 1, L"RedeyeApp.exe");
            if (GetFileAttributesW(app) != INVALID_FILE_ATTRIBUTES) lstrcpynW(exe, app, MAX_PATH * 2);
        }
        wsprintfW(cmd, L"\"%s\"", exe);
        STARTUPINFOW si = { sizeof(si) };
        PROCESS_INFORMATION pi;
        if (CreateProcessW(exe, cmd, NULL, NULL, FALSE, DETACHED_PROCESS, NULL, NULL, &si, &pi)) {
            CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
        }
    }
    ExitProcess(0);
}

// The preview, the agent request card and the agent commands' window access.
#include "agent_win.c"

// Self-update.
#include "update_win.c"
