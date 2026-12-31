// Scrolling capture on Windows: a thin frame around the area, which clicks and scrolling go through,
// and a panel beside it that the core paints (src/scroll.blood). Both stay out of the frames taken
// meanwhile.
#include "redeye_win.h"
#include <stdio.h>
#include "../common/canvas_script.h"

#define S_BG RGB(0x17, 0x19, 0x1C)
#define S_LINE RGB(0x3A, 0x3E, 0x46)
#define S_RED RGB(0xFF, 0x5A, 0x5F)

static HWND g_frame, g_side;
static double g_scale = 2;
static int g_fixed_w, g_fixed_h;
static RECT g_work;                // the display without its taskbar
static RECT g_grow;                // where the panel goes with its next picture; empty: it stays
#define SP(v) ((int)((v) * g_scale + 0.5))
static HBITMAP g_pic;
static uint8_t *g_bits;
static int g_pw, g_ph;
static RedeyeInput g_queue[64];
static int g_head, g_count;

static void push(uint32_t kind, int x, int y) {
    if (g_count && kind == IN_MOVE && g_queue[(g_head + g_count - 1) % 64].kind == IN_MOVE) g_count--;
    if (g_count == 64) return;
    RedeyeInput in = { .kind = kind, .x = x, .y = y };
    g_queue[(g_head + g_count++) % 64] = in;
}

static void s_fill(HDC dc, const RECT *r, COLORREF c) { HBRUSH b = CreateSolidBrush(c); FillRect(dc, r, b); DeleteObject(b); }

static LRESULT CALLBACK side_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;       // the window being scrolled keeps the keyboard
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        if (g_pic) {
            HDC mem = CreateCompatibleDC(dc);
            HGDIOBJ old = SelectObject(mem, g_pic);
            BitBlt(dc, 0, 0, g_pw, g_ph, mem, 0, 0, SRCCOPY);
            SelectObject(mem, old);
            DeleteDC(mem);
        } else {
            RECT c; GetClientRect(w, &c);
            s_fill(dc, &c, S_BG);
        }
        EndPaint(w, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN: SetCapture(w); push(IN_DOWN, GET_X_LPARAM(lp), GET_Y_LPARAM(lp)); return 0;
    case WM_LBUTTONUP: ReleaseCapture(); push(IN_UP, GET_X_LPARAM(lp), GET_Y_LPARAM(lp)); return 0;
    case WM_MOUSEMOVE: {
        TRACKMOUSEEVENT t = { sizeof(t), TME_LEAVE, w, 0 };
        TrackMouseEvent(&t);
        push(IN_MOVE, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;
    }
    case WM_MOUSELEAVE: push(IN_MOVE, -1, -1); return 0;
    case WM_HOTKEY:                                    // Esc
    case WM_CLOSE: push(IN_CLOSE, 0, 0); return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

static LRESULT CALLBACK frame_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        RECT c; GetClientRect(w, &c);
        s_fill(dc, &c, S_RED);
        EndPaint(w, &ps);
        return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

// `x`..`h` is the area in pixels from the display's top left, the panel's sizes are in points; see
// src/host.blood.
int32_t redeye_scroll_open(int64_t x, int64_t y, int64_t w, int64_t h, uint32_t index,
                           uint32_t fw, uint32_t fh, uint32_t bw, uint32_t bh) {
    (void)bw; (void)bh;   // the panel may cover the area here, so the small bar is never needed
    rd_init();
    g_head = g_count = 0;
    if (redeye_script_active()) { g_fixed_w = (int)fw; g_fixed_h = (int)fh; g_scale = 2; return 1; }
    RECT mon;
    if (!rd_monitor_rect(index, &mon)) return 0;
    HINSTANCE inst = GetModuleHandleW(NULL);
    static int registered;
    if (!registered) {
        WNDCLASSW wc = {0};
        wc.hInstance = inst;
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        wc.lpfnWndProc = side_proc; wc.lpszClassName = L"RedeyeScrollPanel";
        RegisterClassW(&wc);
        wc.lpfnWndProc = frame_proc; wc.lpszClassName = L"RedeyeScrollFrame";
        RegisterClassW(&wc);
        registered = 1;
    }
    RECT area = { mon.left + (LONG)x, mon.top + (LONG)y, mon.left + (LONG)(x + w), mon.top + (LONG)(y + h) };
    const DWORD ex = WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
    g_side = CreateWindowExW(ex, L"RedeyeScrollPanel", L"Redeye", WS_POPUP, area.left, area.top, 10, 10, NULL, NULL, inst, NULL);
    if (!g_side) return 0;
    UINT dpi = GetDpiForWindow(g_side);
    g_scale = (dpi ? dpi : 96) / 96.0;

    // The frame is only its edge, all of it outside the area; the middle is not part of the window.
    int e = SP(3) < 2 ? 2 : SP(3), ow = (int)w + 2 * e, oh = (int)h + 2 * e;
    g_frame = CreateWindowExW(ex | WS_EX_TRANSPARENT | WS_EX_LAYERED, L"RedeyeScrollFrame", L"Redeye", WS_POPUP,
                              area.left - e, area.top - e, ow, oh, NULL, NULL, inst, NULL);
    if (g_frame) {
        HRGN outer = CreateRectRgn(0, 0, ow, oh), inner = CreateRectRgn(e, e, ow - e, oh - e);
        CombineRgn(outer, outer, inner, RGN_DIFF);
        DeleteObject(inner);
        SetWindowRgn(g_frame, outer, FALSE);           // the window owns the region now
        SetLayeredWindowAttributes(g_frame, 0, 255, LWA_ALPHA);
        SetWindowDisplayAffinity(g_frame, 0x11 /* WDA_EXCLUDEFROMCAPTURE */);
    }
    // To the right of the area, else to its left, else over its right edge: it is not in the picture.
    MONITORINFO mi = { sizeof(mi) };
    GetMonitorInfoW(MonitorFromRect(&area, MONITOR_DEFAULTTONEAREST), &mi);
    g_work = mi.rcWork;
    SetRectEmpty(&g_grow);
    int pw = SP(fw), ph = SP(fh), room = mi.rcWork.bottom - mi.rcWork.top - SP(16);
    if (ph > room) ph = room;
    int px = area.right + SP(14), py = area.top;
    if (px + pw + SP(8) > mi.rcWork.right) px = area.left - SP(14) - pw;
    if (px < mi.rcWork.left + SP(8)) px = (area.right < mi.rcWork.right ? area.right : mi.rcWork.right) - pw - SP(16);
    if (py + ph + SP(8) > mi.rcWork.bottom) py = mi.rcWork.bottom - ph - SP(8);
    if (py < mi.rcWork.top + SP(8)) py = mi.rcWork.top + SP(8);
    int round = 2;
    COLORREF line = S_LINE;
    DwmSetWindowAttribute(g_side, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &round, sizeof(round));
    DwmSetWindowAttribute(g_side, 34 /* DWMWA_BORDER_COLOR */, &line, sizeof(line));
    SetWindowDisplayAffinity(g_side, 0x11);
    // Not ShowWindow: its first call is overridden when the program itself was started hidden.
    if (g_frame) SetWindowPos(g_frame, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    SetWindowPos(g_side, HWND_TOPMOST, px, py, pw, ph, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    // The window being scrolled keeps the keyboard, so Esc has to be a global key meanwhile.
    RegisterHotKey(g_side, 1, MOD_NOREPEAT, VK_ESCAPE);
    rd_pump(30);
    return 1;
}

// Makes the panel `h` points tall, at most what the display holds. The top stays where it is until the
// bottom would pass the edge.
void redeye_scroll_grow(uint32_t h) {
    if (!g_side) {                                     // scripted: as on a display 1000 points high
        int most = h > 1000 ? 1000 : (int)h;
        if (most > g_fixed_h) g_fixed_h = most;
        return;
    }
    RECT r;
    GetWindowRect(g_side, &r);
    int room = g_work.bottom - g_work.top - SP(16), ph = h * g_scale > room ? room : SP(h);
    if (ph <= r.bottom - r.top) return;
    int top = r.top;
    if (top + ph + SP(8) > g_work.bottom) top = g_work.bottom - ph - SP(8);
    // Neither moved nor painted yet: the next picture does both at once.
    g_grow.left = r.left; g_grow.top = top; g_grow.right = r.right; g_grow.bottom = top + ph;
}

void redeye_scroll_size(uint32_t *w, uint32_t *h, double *scale) {
    if (g_side) {
        RECT c; GetClientRect(g_side, &c);
        if (g_grow.bottom) c.bottom = g_grow.bottom - g_grow.top;
        *w = (uint32_t)c.right; *h = (uint32_t)c.bottom;
    } else { *w = (uint32_t)(g_fixed_w * g_scale); *h = (uint32_t)(g_fixed_h * g_scale); }
    *scale = g_scale;
}

static void drop_picture(void) { if (g_pic) DeleteObject(g_pic); g_pic = NULL; g_bits = NULL; g_pw = g_ph = 0; }

void redeye_scroll_present(const uint8_t *px, size_t len, uint32_t w, uint32_t h) {
    if ((size_t)w * h * 4 > len || !w || !h) return;
    redeye_script_picture(px, w, h);
    if (!g_side) return;
    if (!g_pic || g_pw != (int)w || g_ph != (int)h) {
        drop_picture();
        BITMAPINFO bi = {0};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = (LONG)w; bi.bmiHeader.biHeight = -(LONG)h;
        bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
        void *bits = NULL;
        g_pic = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
        if (!g_pic) return;
        g_bits = (uint8_t *)bits; g_pw = (int)w; g_ph = (int)h;
    }
    GdiFlush();
    for (size_t i = 0, n = (size_t)w * h; i < n; i++) {
        g_bits[i * 4] = px[i * 4 + 2]; g_bits[i * 4 + 1] = px[i * 4 + 1]; g_bits[i * 4 + 2] = px[i * 4]; g_bits[i * 4 + 3] = 255;
    }
    if (g_grow.bottom) {
        RECT to = g_grow;
        SetRectEmpty(&g_grow);
        SetWindowPos(g_side, NULL, to.left, to.top, to.right - to.left, to.bottom - to.top, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    InvalidateRect(g_side, NULL, FALSE);
    UpdateWindow(g_side);
}

void redeye_scroll_event(RedeyeInput *ev, uint32_t wait_ms) {
    if (!g_side) { redeye_script_next(ev, g_scale); return; }
    ULONGLONG end = GetTickCount64() + wait_ms;
    for (;;) {
        MSG m;
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
        ULONGLONG now = GetTickCount64();
        if (g_count || now >= end) break;
        MsgWaitForMultipleObjectsEx(0, NULL, (DWORD)(end - now), QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }
    memset(ev, 0, sizeof(*ev));
    if (!g_count) return;
    *ev = g_queue[g_head];
    g_head = (g_head + 1) % 64;
    g_count--;
}

void redeye_scroll_hide(void) {}   // nothing of ours is in the frames

void redeye_scroll_close(void) {
    if (g_side) { UnregisterHotKey(g_side, 1); DestroyWindow(g_side); g_side = NULL; }
    if (g_frame) { DestroyWindow(g_frame); g_frame = NULL; }
    drop_picture();
}

// Always possible here, but one at a time: two would each wait for the same Esc. The lock goes away
// with this process.
int32_t redeye_scroll_ready(void) {
    static HANDLE turn;
    if (turn) return 0;
    turn = CreateMutexW(NULL, FALSE, L"Local\\RedeyeScroll");
    if (!turn) return 0;
    DWORD got = WaitForSingleObject(turn, 0);
    if (got == WAIT_OBJECT_0 || got == WAIT_ABANDONED) return 0;
    CloseHandle(turn);
    turn = NULL;
    static const char why[] = "Scrolling capture is already running";
    if (!redeye_tell((const uint8_t *)why, sizeof why - 1)) fprintf(stderr, "redeye: %s\n", why);
    return 1;
}
