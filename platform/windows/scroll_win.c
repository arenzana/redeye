// Scrolling capture on Windows: a thin frame around the area and a small bar with Done and Cancel.
// Clicks and scrolling go through the frame. Both windows stay out of the frames taken meanwhile.
#include "redeye_win.h"

#include <stdio.h>

#define S_BG RGB(0x17, 0x19, 0x1C)
#define S_LINE RGB(0x3A, 0x3E, 0x46)
#define S_TEXT RGB(0xE6, 0xE8, 0xEC)
#define S_WARN RGB(0xFF, 0x8A, 0x8E)
#define S_RED RGB(0xFF, 0x5A, 0x5F)
#define S_REDFILL RGB(0xC7, 0x35, 0x3A)

static HWND g_frame, g_bar;
static int g_state;                    // 0 going on, 1 Done, 2 Cancel
static double g_k = 1;
static int g_w, g_h, g_lost, g_pressed, g_over;
static RECT g_btn[2];
static wchar_t g_note[64];
static HFONT g_font, g_bold;

static int sp(double v) { return (int)(v * g_k + 0.5); }

static void s_fill(HDC dc, const RECT *r, COLORREF c) { HBRUSH b = CreateSolidBrush(c); FillRect(dc, r, b); DeleteObject(b); }

static int s_width(HFONT f, const wchar_t *t) {
    HDC dc = CreateCompatibleDC(NULL);
    HGDIOBJ old = SelectObject(dc, f);
    SIZE sz = {0};
    GetTextExtentPoint32W(dc, t, (int)wcslen(t), &sz);
    SelectObject(dc, old);
    DeleteDC(dc);
    return sz.cx;
}

static void bar_draw(HDC dc) {
    RECT all = { 0, 0, g_w, g_h };
    s_fill(dc, &all, S_BG);
    HPEN edge = CreatePen(PS_SOLID, 1, S_LINE);
    HGDIOBJ op = SelectObject(dc, edge), ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Rectangle(dc, 0, 0, g_w, g_h);
    SelectObject(dc, op); SelectObject(dc, ob);
    DeleteObject(edge);
    SetBkMode(dc, TRANSPARENT);
    HGDIOBJ of = SelectObject(dc, g_font);
    SetTextColor(dc, g_lost ? S_WARN : S_TEXT);
    RECT t = { sp(16), 0, g_btn[0].left - sp(8), g_h };
    DrawTextW(dc, g_note, -1, &t, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    SelectObject(dc, g_bold);
    SetTextColor(dc, RGB(255, 255, 255));
    for (int i = 0; i < 2; i++) {
        int down = g_pressed == i + 1 && g_over == i + 1;
        COLORREF face = i == 0 ? (down ? RGB(0xA9, 0x2B, 0x30) : S_REDFILL) : (down ? RGB(0x2A, 0x2D, 0x33) : RGB(0x1E, 0x20, 0x24));
        HBRUSH br = CreateSolidBrush(face);
        HPEN pen = CreatePen(PS_SOLID, 1, i == 0 ? face : S_LINE);
        HGDIOBJ o1 = SelectObject(dc, br), o2 = SelectObject(dc, pen);
        RoundRect(dc, g_btn[i].left, g_btn[i].top, g_btn[i].right, g_btn[i].bottom, sp(10), sp(10));
        SelectObject(dc, o1); SelectObject(dc, o2);
        DeleteObject(br); DeleteObject(pen);
        RECT r = g_btn[i];
        DrawTextW(dc, i == 0 ? T("Done") : T("Cancel"), -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
    SelectObject(dc, of);
}

static int bar_hit(LPARAM lp) {
    POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
    return PtInRect(&g_btn[0], p) ? 1 : PtInRect(&g_btn[1], p) ? 2 : 0;
}

static LRESULT CALLBACK bar_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;       // the window being scrolled keeps the keyboard
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps), mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, g_w, g_h);
        HGDIOBJ old = SelectObject(mem, bmp);
        bar_draw(mem);
        BitBlt(dc, 0, 0, g_w, g_h, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp); DeleteDC(mem);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN:
        g_pressed = g_over = bar_hit(lp);
        if (g_pressed) SetCapture(w);
        InvalidateRect(w, NULL, FALSE);
        return 0;
    case WM_MOUSEMOVE:
        if (g_pressed && bar_hit(lp) != g_over) { g_over = bar_hit(lp); InvalidateRect(w, NULL, FALSE); }
        return 0;
    case WM_LBUTTONUP: {
        int hit = bar_hit(lp), was = g_pressed;
        g_pressed = 0;
        if (was) ReleaseCapture();
        if (was && hit == was) g_state = hit;
        InvalidateRect(w, NULL, FALSE);
        return 0;
    }
    case WM_CAPTURECHANGED: g_pressed = 0; return 0;
    case WM_HOTKEY: g_state = 2; return 0;             // Esc
    case WM_CLOSE: g_state = 2; return 0;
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

static void bar_layout(double k) {
    g_k = k;
    if (g_font) { DeleteObject(g_font); DeleteObject(g_bold); }
    g_font = CreateFontW(-sp(13), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_bold = CreateFontW(-sp(13), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    int a = s_width(g_font, T("Scroll slowly through the area")), b = s_width(g_font, T("Too fast: scroll back a little"));
    int x = sp(16) + (a > b ? a : b) + sp(20);
    g_h = sp(48);
    const wchar_t *names[2] = { T("Done"), T("Cancel") };
    for (int i = 0; i < 2; i++) {
        int w = s_width(g_bold, names[i]) + sp(24);
        SetRect(&g_btn[i], x, sp(10), x + w, sp(38));
        x += w + sp(8);
    }
    g_w = x + sp(2);
}

static void bar_snapshot(void) {
    wchar_t path[MAX_PATH * 2];
    DWORD n = GetEnvironmentVariableW(L"REDEYE_SCROLL_SNAPSHOT", path, MAX_PATH * 2);
    if (!n || n >= MAX_PATH * 2) return;
    double was = g_k;
    bar_layout(2);
    HDC screen = GetDC(NULL), dc = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateCompatibleBitmap(screen, g_w, g_h);
    ReleaseDC(NULL, screen);
    HGDIOBJ old = SelectObject(dc, bmp);
    bar_draw(dc);
    SelectObject(dc, old);
    DeleteDC(dc);
    rd_save_png(bmp, path);
    DeleteObject(bmp);
    bar_layout(was);
}

// `x`..`h` is the area in pixels from the display's top left. 0 ok, 1 it could not open.
int32_t redeye_scroll_open(int64_t x, int64_t y, int64_t w, int64_t h, uint32_t index) {
    rd_init();
    RECT mon;
    if (!rd_monitor_rect(index, &mon)) return 1;
    g_state = g_lost = g_pressed = 0;
    lstrcpynW(g_note, T("Scroll slowly through the area"), 64);
    HINSTANCE inst = GetModuleHandleW(NULL);
    static int registered;
    if (!registered) {
        WNDCLASSW wc = {0};
        wc.hInstance = inst;
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        wc.lpfnWndProc = bar_proc; wc.lpszClassName = L"RedeyeScrollBar";
        RegisterClassW(&wc);
        wc.lpfnWndProc = frame_proc; wc.lpszClassName = L"RedeyeScrollFrame";
        RegisterClassW(&wc);
        registered = 1;
    }
    RECT area = { mon.left + (LONG)x, mon.top + (LONG)y, mon.left + (LONG)(x + w), mon.top + (LONG)(y + h) };
    const DWORD ex = WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
    g_bar = CreateWindowExW(ex, L"RedeyeScrollBar", L"Redeye", WS_POPUP, area.left, area.top, 10, 10, NULL, NULL, inst, NULL);
    if (!g_bar) return 1;
    UINT dpi = GetDpiForWindow(g_bar);
    bar_layout((dpi ? dpi : 96) / 96.0);
    bar_snapshot();
    wchar_t v[4];
    if (GetEnvironmentVariableW(L"REDEYE_ONBOARD_HIDDEN", v, 4)) { g_state = 2; return 0; }

    // The frame is only its edge, all of it outside the area; the middle is not part of the window.
    int e = sp(3) < 2 ? 2 : sp(3), fw = (int)w + 2 * e, fh = (int)h + 2 * e;
    g_frame = CreateWindowExW(ex | WS_EX_TRANSPARENT | WS_EX_LAYERED, L"RedeyeScrollFrame", L"Redeye", WS_POPUP,
                              area.left - e, area.top - e, fw, fh, NULL, NULL, inst, NULL);
    if (g_frame) {
        HRGN outer = CreateRectRgn(0, 0, fw, fh), inner = CreateRectRgn(e, e, fw - e, fh - e);
        CombineRgn(outer, outer, inner, RGN_DIFF);
        DeleteObject(inner);
        SetWindowRgn(g_frame, outer, FALSE);           // the window owns the region now
        SetLayeredWindowAttributes(g_frame, 0, 255, LWA_ALPHA);
        SetWindowDisplayAffinity(g_frame, 0x11 /* WDA_EXCLUDEFROMCAPTURE */);
    }
    // Under the area, else above it, else over its bottom edge (it is left out of the picture).
    MONITORINFO mi = { sizeof(mi) };
    GetMonitorInfoW(MonitorFromRect(&area, MONITOR_DEFAULTTONEAREST), &mi);
    int by = area.bottom + sp(12), bx = (area.left + area.right - g_w) / 2;
    if (by + g_h > mi.rcWork.bottom) by = area.top - g_h - sp(12);
    if (by < mi.rcWork.top) by = mi.rcWork.bottom - g_h - sp(16);
    if (bx > mi.rcWork.right - g_w - sp(8)) bx = mi.rcWork.right - g_w - sp(8);
    if (bx < mi.rcWork.left + sp(8)) bx = mi.rcWork.left + sp(8);
    int round = 2;
    COLORREF line = S_LINE;
    DwmSetWindowAttribute(g_bar, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &round, sizeof(round));
    DwmSetWindowAttribute(g_bar, 34 /* DWMWA_BORDER_COLOR */, &line, sizeof(line));
    SetWindowDisplayAffinity(g_bar, 0x11);
    // Not ShowWindow: its first call is overridden when the program itself was started hidden.
    if (g_frame) SetWindowPos(g_frame, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    SetWindowPos(g_bar, HWND_TOPMOST, bx, by, g_w, g_h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    // The window being scrolled keeps the keyboard, so Esc has to be a global key meanwhile.
    RegisterHotKey(g_bar, 1, MOD_NOREPEAT, VK_ESCAPE);
    rd_pump(30);
    return 0;
}

void redeye_scroll_show(uint32_t height, int32_t lost) {
    if (lost) lstrcpynW(g_note, T("Too fast: scroll back a little"), 64);
    else _snwprintf(g_note, 63, L"%u px", height);
    g_lost = lost != 0;
    if (g_bar) InvalidateRect(g_bar, NULL, FALSE);
}

int32_t redeye_scroll_poll(uint32_t wait_ms) {
    ULONGLONG end = GetTickCount64() + wait_ms;
    for (;;) {
        MSG m;
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
        ULONGLONG now = GetTickCount64();
        if (g_state || now >= end) return g_state;
        MsgWaitForMultipleObjectsEx(0, NULL, (DWORD)(end - now), QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }
}

void redeye_scroll_close(void) {
    if (g_bar) { UnregisterHotKey(g_bar, 1); DestroyWindow(g_bar); g_bar = NULL; }
    if (g_frame) { DestroyWindow(g_frame); g_frame = NULL; }
}
