// The canvas on Windows: a window that shows whatever picture the core paints and reports input to
// it. The mark-up editor uses it as a normal window, the history bar as a strip along the top of the
// screen. What the input means is decided in src/markup.blood and src/history.blood.
#include "redeye_win.h"
#include "../common/canvas_script.h"

#include <math.h>
#include <stdio.h>

enum { CANVAS_WINDOW = 1, CANVAS_BAR = 2 };
enum { K_ESC = 1, K_ENTER = 3, K_BACK = 4, K_DEL = 5, K_LEFT = 6, K_RIGHT = 7, K_UP = 8, K_DOWN = 9 };
#define C_CANVAS RGB(0x10, 0x11, 0x14)

static HWND g_cv;
static uint32_t g_cv_kind;
static double g_cv_scale = 2;
static int g_fixed_w, g_fixed_h;        // points, when a script runs and there is no window
static int g_min_w, g_min_h;            // the editor's smallest size, in points
static RedeyeInput g_queue[128];
static int g_head, g_count;
static int g_down, g_dragging, g_ready;
static HCURSOR g_cursor;
static WCHAR g_high;                    // the first half of a character outside the basic plane
static HBITMAP g_pic;                   // the last picture
static uint8_t *g_pic_bits;
static int g_pic_w, g_pic_h;

static void push(RedeyeInput in) {
    // Only the newest position matters, so a slow repaint never falls behind the pointer.
    if (g_count && (in.kind == IN_MOVE || in.kind == IN_DRAG || in.kind == IN_SIZE)) {
        RedeyeInput *last = &g_queue[(g_head + g_count - 1) % 128];
        if (last->kind == in.kind) { *last = in; return; }
    }
    if (g_count == 128) return;
    g_queue[(g_head + g_count++) % 128] = in;
}
static void push_kind(uint32_t kind) { RedeyeInput in = { .kind = kind }; push(in); }
static void push_at(uint32_t kind, LPARAM lp) {
    RedeyeInput in = { .kind = kind, .x = GET_X_LPARAM(lp), .y = GET_Y_LPARAM(lp) };
    push(in);
}

static void canvas_paint(HWND w, HDC dc) {
    RECT c; GetClientRect(w, &c);
    if (g_pic) {
        HDC mem = CreateCompatibleDC(dc);
        HGDIOBJ old = SelectObject(mem, g_pic);
        BitBlt(dc, 0, 0, g_pic_w, g_pic_h, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteDC(mem);
        ExcludeClipRect(dc, 0, 0, g_pic_w, g_pic_h);
    }
    HBRUSH b = CreateSolidBrush(C_CANVAS);
    FillRect(dc, &c, b);
    DeleteObject(b);
}

static int key_down(WPARAM vk) {
    uint32_t mods = 0, key = 0;
    int ctrl = GetKeyState(VK_CONTROL) < 0, alt = GetKeyState(VK_MENU) < 0;
    if (ctrl && !alt) mods |= 1;                       // Ctrl and Alt together are AltGr: typing
    if (GetKeyState(VK_SHIFT) < 0) mods |= 2;
    if (alt && !ctrl) mods |= 4;
    switch (vk) {
    case VK_ESCAPE: key = K_ESC; break;
    case VK_RETURN: key = K_ENTER; break;
    case VK_BACK: key = K_BACK; break;
    case VK_DELETE: key = K_DEL; break;
    case VK_LEFT: key = K_LEFT; break;
    case VK_RIGHT: key = K_RIGHT; break;
    case VK_UP: key = K_UP; break;
    case VK_DOWN: key = K_DOWN; break;
    }
    if (key) { RedeyeInput in = { .kind = IN_KEY, .key = key, .mods = mods }; push(in); return 1; }
    if (mods & 1) {
        if (vk == 'W') { push_kind(IN_CLOSE); return 1; }
        UINT ch = MapVirtualKeyW((UINT)vk, MAPVK_VK_TO_CHAR) & 0x7FFFFFFF;
        if (ch >= 'A' && ch <= 'Z') ch += 32;
        if (ch >= 32) { RedeyeInput in = { .kind = IN_KEY, .mods = mods, .ch = ch }; push(in); return 1; }
    }
    return 0;
}

static LRESULT CALLBACK canvas_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        canvas_paint(w, dc);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) { push_kind(IN_SIZE); InvalidateRect(w, NULL, FALSE); }
        return 0;
    case WM_GETMINMAXINFO:
        if (g_cv_kind == CANVAS_WINDOW && g_min_w) {
            UINT dpi = GetDpiForWindow(w);
            if (!dpi) dpi = 96;
            RECT r = { 0, 0, MulDiv(g_min_w, (int)dpi, 96), MulDiv(g_min_h, (int)dpi, 96) };
            AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);
            ((MINMAXINFO *)lp)->ptMinTrackSize.x = r.right - r.left;
            ((MINMAXINFO *)lp)->ptMinTrackSize.y = r.bottom - r.top;
        }
        return 0;
    case WM_DPICHANGED: {
        const RECT *r = (const RECT *)lp;
        if (g_cv_kind == CANVAS_WINDOW)
            SetWindowPos(w, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        push_kind(IN_SIZE);
        return 0;
    }
    case WM_LBUTTONDOWN: g_down = 1; SetCapture(w); push_at(IN_DOWN, lp); return 0;
    case WM_LBUTTONUP:
        if (g_down) { g_down = 0; ReleaseCapture(); push_at(IN_UP, lp); }
        return 0;
    case WM_MOUSEMOVE: push_at(g_down ? IN_DRAG : IN_MOVE, lp); return 0;
    case WM_CAPTURECHANGED:
        // Something else took the mouse in the middle of a press: it ends here.
        if (g_down && !g_dragging) {
            g_down = 0;
            POINT p; GetCursorPos(&p); ScreenToClient(w, &p);
            RedeyeInput in = { .kind = IN_UP, .x = p.x, .y = p.y };
            push(in);
        }
        return 0;
    case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL: {
        // A wheel that only turns one way moves the bar sideways too.
        double d = GET_WHEEL_DELTA_WPARAM(wp) / 120.0 * 100.0 * g_cv_scale;
        RedeyeInput in = { .kind = IN_WHEEL, .x = msg == WM_MOUSEWHEEL ? -d : d };
        push(in);
        return 0;
    }
    case WM_KEYDOWN: if (key_down(wp)) return 0; break;
    case WM_CHAR: {
        uint32_t ch = (uint32_t)wp;
        if (IS_HIGH_SURROGATE(ch)) { g_high = (WCHAR)ch; return 0; }
        if (IS_LOW_SURROGATE(ch)) {
            if (!g_high) return 0;
            ch = 0x10000 + (((uint32_t)g_high - 0xD800) << 10) + (ch - 0xDC00);
        }
        g_high = 0;
        if (ch >= 32 && ch != 127) { RedeyeInput in = { .kind = IN_TEXT, .ch = ch }; push(in); }
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) { SetCursor(g_cursor ? g_cursor : LoadCursorW(NULL, IDC_ARROW)); return TRUE; }
        break;
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE && g_cv_kind == CANVAS_BAR && g_ready && !g_dragging) push_kind(IN_CLOSE);
        break;
    case WM_CLOSE: push_kind(IN_CLOSE); return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

// Opens the window. `w` and `h` are points; a bar is as wide as the display. 0 ok, 1 it failed.
int32_t redeye_canvas_open(uint32_t kind, const uint8_t *title, size_t n, uint32_t w, uint32_t h) {
    rd_init();
    g_head = g_count = g_down = g_dragging = g_ready = 0;
    g_high = 0;
    g_cv_kind = kind;
    if (redeye_script_active()) {
        g_fixed_w = w ? (int)w : 1280;
        g_fixed_h = (int)h;
        g_cv_scale = 2;
        return 0;
    }
    HINSTANCE inst = GetModuleHandleW(NULL);
    static int registered;
    if (!registered) {
        WNDCLASSW wc = {0};
        wc.lpfnWndProc = canvas_proc;
        wc.hInstance = inst;
        wc.lpszClassName = L"RedeyeCanvas";
        wc.hIcon = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE);
        if (!RegisterClassW(&wc)) return 1;
        registered = 1;
    }
    POINT cur = {0, 0};
    GetCursorPos(&cur);
    MONITORINFO mi = { sizeof(mi) };
    GetMonitorInfoW(MonitorFromPoint(cur, MONITOR_DEFAULTTOPRIMARY), &mi);
    RECT work = mi.rcWork;
    int ww = work.right - work.left, wh = work.bottom - work.top;
    wchar_t *t = rd_wide(title, n);
    DWORD style = kind == CANVAS_BAR ? WS_POPUP : WS_OVERLAPPEDWINDOW;
    DWORD ex = kind == CANVAS_BAR ? WS_EX_TOPMOST | WS_EX_TOOLWINDOW : 0;
    // Made on the right monitor first; its size then follows from that monitor's scale.
    g_min_w = g_min_h = 0;
    g_cv = CreateWindowExW(ex, L"RedeyeCanvas", t && *t ? t : L"Redeye", style, work.left, work.top, 200, 100, NULL, NULL, inst, NULL);
    free(t);
    if (!g_cv) return 1;
    UINT dpi = GetDpiForWindow(g_cv);
    g_cv_scale = (dpi ? dpi : 96) / 96.0;
    if (kind == CANVAS_BAR) {
        COLORREF line = RGB(0x2A, 0x2D, 0x33);
        DwmSetWindowAttribute(g_cv, 34 /* DWMWA_BORDER_COLOR */, &line, sizeof(line));
        SetWindowPos(g_cv, HWND_TOPMOST, work.left, work.top, ww, (int)(h * g_cv_scale + 0.5), SWP_NOACTIVATE);
    } else {
        BOOL dark = TRUE;
        DwmSetWindowAttribute(g_cv, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
        RECT r = { 0, 0, (int)(w * g_cv_scale + 0.5), (int)(h * g_cv_scale + 0.5) };
        AdjustWindowRectExForDpi(&r, style, FALSE, 0, dpi ? dpi : 96);
        int fw = r.right - r.left, fh = r.bottom - r.top;
        if (fw > ww - 40) fw = ww - 40;
        if (fh > wh - 40) fh = wh - 40;
        SetWindowPos(g_cv, NULL, work.left + (ww - fw) / 2, work.top + (wh - fh) / 2, fw, fh, SWP_NOZORDER | SWP_NOACTIVATE);
        RECT c; GetClientRect(g_cv, &c);
        int pw = (int)(c.right / g_cv_scale), ph = (int)(c.bottom / g_cv_scale);
        g_min_w = pw < 900 ? pw : 900;
        g_min_h = ph < 420 ? ph : 420;
    }
    g_cursor = LoadCursorW(NULL, IDC_ARROW);
    rd_bring_front(g_cv);
    g_head = g_count = 0;       // what arrived while it was being built
    g_ready = 1;
    return 0;
}

// The picture the window needs, in pixels, and the pixels per point.
void redeye_canvas_size(uint32_t *w, uint32_t *h, double *scale) {
    if (g_cv) {
        RECT c; GetClientRect(g_cv, &c);
        UINT dpi = GetDpiForWindow(g_cv);
        g_cv_scale = (dpi ? dpi : 96) / 96.0;
        *w = (uint32_t)c.right; *h = (uint32_t)c.bottom;
    } else {
        *w = (uint32_t)(g_fixed_w * g_cv_scale); *h = (uint32_t)(g_fixed_h * g_cv_scale);
    }
    *scale = g_cv_scale;
}

static void take_messages(void) {
    MSG m;
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
}

void redeye_canvas_event(RedeyeInput *ev, uint32_t wait_ms) {
    if (!g_cv) { redeye_script_next(ev, g_cv_scale); return; }
    ULONGLONG end = GetTickCount64() + wait_ms;
    // Take in whatever is waiting, so a burst of movement is one repaint.
    take_messages();
    while (!g_count) {
        ULONGLONG now = GetTickCount64();
        if (now >= end) break;
        MsgWaitForMultipleObjectsEx(0, NULL, (DWORD)(end - now), QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        take_messages();
    }
    memset(ev, 0, sizeof(*ev));
    if (!g_count) return;
    *ev = g_queue[g_head];
    g_head = (g_head + 1) % 128;
    g_count--;
}

void redeye_canvas_present(const uint8_t *px, size_t len, uint32_t w, uint32_t h) {
    if ((size_t)w * h * 4 > len || !w || !h) return;
    redeye_script_picture(px, w, h);
    if (!g_cv) return;
    if (!g_pic || g_pic_w != (int)w || g_pic_h != (int)h) {
        if (g_pic) DeleteObject(g_pic);
        BITMAPINFO bi = {0};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = (LONG)w; bi.bmiHeader.biHeight = -(LONG)h;
        bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
        void *bits = NULL;
        g_pic = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
        g_pic_bits = (uint8_t *)bits;
        g_pic_w = (int)w; g_pic_h = (int)h;
        if (!g_pic) return;
    }
    GdiFlush();
    size_t n = (size_t)w * h;
    for (size_t i = 0; i < n; i++) {
        g_pic_bits[i * 4] = px[i * 4 + 2];
        g_pic_bits[i * 4 + 1] = px[i * 4 + 1];
        g_pic_bits[i * 4 + 2] = px[i * 4];
        g_pic_bits[i * 4 + 3] = 255;
    }
    InvalidateRect(g_cv, NULL, FALSE);
    UpdateWindow(g_cv);
}

// The same few fonts are asked for on every repaint. 10 more than a face is the same one for Chinese.
static HFONT canvas_font(int size, uint32_t face) {
    static struct { int size; uint32_t face; HFONT f; } kept[12];
    static int next;
    for (int i = 0; i < 12; i++) if (kept[i].f && kept[i].size == size && kept[i].face == face) return kept[i].f;
    HFONT f = CreateFontW(-size, 0, 0, 0, face % 10 == 1 ? FW_SEMIBOLD : FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                          ANTIALIASED_QUALITY, 0, face == 2 ? L"Consolas" : face >= 10 ? L"Microsoft YaHei UI" : L"Segoe UI");
    if (!f) return NULL;
    if (kept[next].f) DeleteObject(kept[next].f);
    kept[next].size = size; kept[next].face = face; kept[next].f = f;
    next = (next + 1) % 12;
    return f;
}

// Draws one line of text into an 8-bit coverage mask. 0 ok, 1 it does not fit.
int32_t redeye_canvas_text(const uint8_t *text, size_t n, double size, uint32_t face,
                           uint8_t *mask, size_t cap, uint32_t *w, uint32_t *h) {
    int px = (int)(size + 0.5);
    wchar_t *t = rd_wide(text, n);
    // Left to itself, Windows takes the Chinese characters of one word from different fonts.
    for (const wchar_t *c = t; c && *c && face < 10; c++) if (*c >= 0x3000 && *c < 0xD800) face += 10;
    HFONT f = canvas_font(px < 1 ? 1 : px, face);
    HDC dc = CreateCompatibleDC(NULL);
    int rc = 1;
    if (t && f && dc) {
        HGDIOBJ of = SelectObject(dc, f);
        SIZE sz = {0};
        int len = (int)wcslen(t);
        GetTextExtentPoint32W(dc, t, len, &sz);
        int pw = sz.cx + 2, ph = sz.cy;
        BITMAPINFO bi = {0};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = pw; bi.bmiHeader.biHeight = -ph;
        bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
        void *bits = NULL;
        HBITMAP bmp = ph > 0 && (size_t)pw * (size_t)ph <= cap ? CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0) : NULL;
        if (bmp && bits) {
            HGDIOBJ ob = SelectObject(dc, bmp);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(255, 255, 255));
            TextOutW(dc, 1, 0, t, len);
            GdiFlush();
            const uint8_t *s = (const uint8_t *)bits;
            size_t all = (size_t)pw * (size_t)ph;
            for (size_t i = 0; i < all; i++) mask[i] = s[i * 4 + 1];
            SelectObject(dc, ob);
            *w = (uint32_t)pw; *h = (uint32_t)ph;
            rc = 0;
        }
        if (bmp) DeleteObject(bmp);
        SelectObject(dc, of);
    }
    if (dc) DeleteDC(dc);
    free(t);
    return rc;
}

void redeye_canvas_cursor(uint32_t shape) {
    if (!g_cv) return;
    g_cursor = LoadCursorW(NULL, shape == 1 ? IDC_CROSS : shape == 2 ? IDC_IBEAM : shape == 3 ? IDC_HAND : IDC_ARROW);
    POINT p; RECT c;
    GetCursorPos(&p); ScreenToClient(g_cv, &p); GetClientRect(g_cv, &c);
    if (PtInRect(&c, p)) SetCursor(g_cursor);
}

int32_t redeye_canvas_main_key(void) { return 0; }

// Drags a file out of the window. Returns when the drag is over: 1 dropped somewhere, 0 not.
int32_t redeye_canvas_drag(const uint8_t *path, size_t n) {
    if (!g_cv || !g_down) return 0;
    wchar_t *p = rd_wide(path, n);
    if (!p) return 0;
    for (wchar_t *c = p; *c; c++) if (*c == L'/') *c = L'\\';
    OleInitialize(NULL);
    IShellItem *item = NULL;
    IDataObject *data = NULL;
    int taken = 0;
    if (SUCCEEDED(SHCreateItemFromParsingName(p, NULL, &IID_IShellItem, (void **)&item)) && item) {
        if (SUCCEEDED(IShellItem_BindToHandler(item, NULL, &BHID_DataObject, &IID_IDataObject, (void **)&data)) && data) {
            g_dragging = 1;
            ReleaseCapture();
            DWORD effect = DROPEFFECT_NONE;
            HRESULT hr = SHDoDragDrop(g_cv, data, NULL, DROPEFFECT_COPY, &effect);
            taken = hr == DRAGDROP_S_DROP && effect != DROPEFFECT_NONE;
            IDataObject_Release(data);
        }
        IShellItem_Release(item);
    }
    free(p);
    take_messages();
    g_down = g_dragging = 0;
    g_head = g_count = 0;
    return taken;
}

void redeye_canvas_close(void) {
    if (!g_cv) return;
    g_ready = 0;
    DestroyWindow(g_cv);
    g_cv = NULL;
    if (g_pic) { DeleteObject(g_pic); g_pic = NULL; }
    rd_pump(20);
}

int64_t redeye_translate(const uint8_t *text, size_t n, uint8_t *out, size_t cap) {
    char buf[1024];
    if (n >= sizeof(buf)) return 0;
    memcpy(buf, text, n); buf[n] = 0;
    const char *t = redeye_tr(buf);
    size_t len = strlen(t);
    if (len > cap) return 0;
    memcpy(out, t, len);
    return (int64_t)len;
}

// ---------------------------------------------------------------------------------------------
// The clipboard's picture as PNG
// ---------------------------------------------------------------------------------------------

typedef struct { UINT32 version; void *debug_cb; BOOL no_thread; BOOL no_codecs; } CvGpStartup;
int WINAPI GdiplusStartup(ULONG_PTR *token, const CvGpStartup *in, void *out);
int WINAPI GdipCreateBitmapFromStream(IStream *s, void **bmp);
int WINAPI GdipSaveImageToStream(void *img, IStream *s, const CLSID *encoder, const void *params);
int WINAPI GdipDisposeImage(void *img);

static uint8_t *g_clip;
static size_t g_clip_len;

static int keep_bytes(const void *p, size_t n) {
    g_clip = (uint8_t *)malloc(n);
    if (!g_clip) return 0;
    memcpy(g_clip, p, n);
    g_clip_len = n;
    return 1;
}

static int is_png(const uint8_t *p, size_t n) { return n > 8 && !memcmp(p, "\x89PNG\r\n\x1a\n", 8); }

// Keeps any picture GDI+ can read (BMP, JPEG, GIF, TIFF) as PNG.
static int keep_converted(const uint8_t *p, size_t n) {
    static const CLSID png = { 0x557CF406, 0x1A04, 0x11D3, { 0x9A, 0x73, 0x00, 0x00, 0xF8, 0x1E, 0xF3, 0x2E } };
    static ULONG_PTR token;
    if (!token) {
        CvGpStartup in = { 1, NULL, FALSE, FALSE };
        if (GdiplusStartup(&token, &in, NULL) != 0) { token = 0; return 0; }
    }
    IStream *in = SHCreateMemStream(p, (UINT)n), *out = NULL;
    void *img = NULL;
    int ok = 0;
    if (in && GdipCreateBitmapFromStream(in, &img) == 0 && img) {
        HGLOBAL g = NULL;
        STATSTG st;
        if (SUCCEEDED(CreateStreamOnHGlobal(NULL, TRUE, &out)) && GdipSaveImageToStream(img, out, &png, NULL) == 0 &&
            SUCCEEDED(IStream_Stat(out, &st, STATFLAG_NONAME)) && SUCCEEDED(GetHGlobalFromStream(out, &g))) {
            void *q = GlobalLock(g);
            if (q) { ok = keep_bytes(q, (size_t)st.cbSize.QuadPart); GlobalUnlock(g); }
        }
    }
    if (img) GdipDisposeImage(img);
    if (out) IStream_Release(out);
    if (in) IStream_Release(in);
    return ok;
}

static int keep_file(const wchar_t *path) {
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    LARGE_INTEGER size;
    int ok = 0;
    if (GetFileSizeEx(f, &size) && size.QuadPart > 0 && size.QuadPart < (256ll << 20)) {
        uint8_t *b = (uint8_t *)malloc((size_t)size.QuadPart);
        DWORD got = 0;
        if (b && ReadFile(f, b, (DWORD)size.QuadPart, &got, NULL) && got == (DWORD)size.QuadPart)
            ok = is_png(b, got) ? keep_bytes(b, got) : keep_converted(b, got);
        free(b);
    }
    CloseHandle(f);
    return ok;
}

// A device-independent bitmap is a BMP file without its first 14 bytes.
static int keep_dib(const uint8_t *p, size_t n) {
    if (n < sizeof(BITMAPINFOHEADER) || n > (1u << 30)) return 0;
    const BITMAPINFOHEADER *b = (const BITMAPINFOHEADER *)p;
    size_t skip = b->biSize;
    if (b->biSize == sizeof(BITMAPINFOHEADER) && b->biCompression == BI_BITFIELDS) skip += 12;
    if (b->biBitCount <= 8) skip += (size_t)(b->biClrUsed ? b->biClrUsed : 1u << b->biBitCount) * 4;
    else skip += (size_t)b->biClrUsed * 4;
    if (skip >= n) return 0;
    uint8_t *f = (uint8_t *)calloc(1, n + 14);
    if (!f) return 0;
    uint32_t all = (uint32_t)(n + 14), at = (uint32_t)(skip + 14);
    f[0] = 'B'; f[1] = 'M';
    memcpy(f + 2, &all, 4); memcpy(f + 10, &at, 4);
    memcpy(f + 14, p, n);
    int ok = keep_converted(f, n + 14);
    free(f);
    return ok;
}

static int64_t give(const uint8_t *p, size_t n, uint8_t *out, size_t cap) {
    if (p && n && n <= cap) memcpy(out, p, n);
    return p ? (int64_t)n : 0;
}

// Image data, or a copied image file. The core asks twice (length, then bytes): the second time it
// gets what was found the first time.
int64_t redeye_paste_png(uint8_t *out, size_t cap) {
    static DWORD from;
    static int looked;
    DWORD now = GetClipboardSequenceNumber();
    if (!looked || now != from) {
        looked = 1; from = now;
        free(g_clip); g_clip = NULL; g_clip_len = 0;
        if (!rd_open_clipboard()) { looked = 0; return 0; }
        int ok = 0;
        HANDLE d = GetClipboardData(RegisterClipboardFormatW(L"PNG"));
        const uint8_t *p = d ? (const uint8_t *)GlobalLock(d) : NULL;
        if (p) { if (is_png(p, GlobalSize(d))) ok = keep_bytes(p, GlobalSize(d)); GlobalUnlock(d); }
        if (!ok && (d = GetClipboardData(CF_HDROP))) {
            wchar_t path[MAX_PATH * 4];
            if (DragQueryFileW((HDROP)d, 0, path, MAX_PATH * 4)) ok = keep_file(path);
        }
        const UINT kinds[2] = { CF_DIB, CF_DIBV5 };        // Windows makes either from any bitmap
        for (int i = 0; i < 2 && !ok; i++) {
            d = GetClipboardData(kinds[i]);
            p = d ? (const uint8_t *)GlobalLock(d) : NULL;
            if (p) { ok = keep_dib(p, GlobalSize(d)); GlobalUnlock(d); }
        }
        CloseClipboard();
    }
    return give(g_clip, g_clip_len, out, cap);
}

// ---------------------------------------------------------------------------------------------
// Another Redeye process
// ---------------------------------------------------------------------------------------------

// Adds one argument, quoted the way Windows programs take their command line apart.
static size_t add_arg(wchar_t *cmd, size_t at, const wchar_t *a, size_t n) {
    if (at) cmd[at++] = L' ';
    cmd[at++] = L'"';
    size_t slashes = 0;
    for (size_t i = 0; i < n; i++) {
        if (a[i] == L'\\') { slashes++; cmd[at++] = L'\\'; continue; }
        if (a[i] == L'"') { while (slashes--) cmd[at++] = L'\\'; cmd[at++] = L'\\'; }
        slashes = 0;
        cmd[at++] = a[i];
    }
    while (slashes--) cmd[at++] = L'\\';       // before the closing quote they count double
    cmd[at++] = L'"';
    return at;
}

// Starts Redeye again with these arguments, separated by newlines. The windowed program is used when
// it sits beside this one, so no console window appears. 0 when it started.
int32_t redeye_spawn(const uint8_t *args, size_t n) {
    wchar_t exe[MAX_PATH * 2], app[MAX_PATH * 2];
    DWORD got = GetModuleFileNameW(NULL, exe, MAX_PATH * 2);
    if (!got || got >= MAX_PATH * 2) return 1;
    lstrcpynW(app, exe, MAX_PATH * 2);
    wchar_t *slash = wcsrchr(app, L'\\');
    if (slash && slash - app < MAX_PATH * 2 - 20) {
        lstrcpyW(slash + 1, L"RedeyeApp.exe");
        if (GetFileAttributesW(app) != INVALID_FILE_ATTRIBUTES) lstrcpynW(exe, app, MAX_PATH * 2);
    }
    wchar_t *a = rd_wide(args, n);
    if (!a) return 1;
    // At worst every character needs one more, plus quotes and a space for each argument.
    wchar_t *cmd = (wchar_t *)calloc((wcslen(a) + wcslen(exe)) * 4 + 16, sizeof(wchar_t));
    int rc = 1;
    if (cmd) {
        size_t at = add_arg(cmd, 0, exe, wcslen(exe));
        for (wchar_t *p = a; ; ) {
            size_t len = wcscspn(p, L"\n");
            at = add_arg(cmd, at, p, len);
            if (!p[len]) break;
            p += len + 1;
        }
        cmd[at] = 0;
        STARTUPINFOW si = { sizeof(si) };
        PROCESS_INFORMATION pi;
        // The previews would be in the picture of a scrolling capture: away until it ends.
        int scroll = wcscspn(a, L"\n") == 6 && !wcsncmp(a, L"scroll", 6);
        if (scroll) rd_scroll_running(1);
        if (CreateProcessW(exe, cmd, NULL, NULL, FALSE, DETACHED_PROCESS, NULL, NULL, &si, &pi)) {
            AllowSetForegroundWindow(pi.dwProcessId);      // its window may come to the front
            CloseHandle(pi.hThread);
            if (scroll) rd_scroll_watch(pi.hProcess); else CloseHandle(pi.hProcess);
            rc = 0;
        } else if (scroll) rd_scroll_running(0);
    }
    free(cmd);
    free(a);
    return rc;
}
