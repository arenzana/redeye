// Redeye on Windows: the corner preview, the agent request card, the confirm step, and what the
// agent commands need (the list of windows, a capture of one window, apps left out of captures).
//
// This file is compiled as part of ui_win.c (it is included at the end of it), so it shares that
// file's colors and the action queue.

#include <tlhelp32.h>

#pragma comment(lib, "version.lib")

enum { ACT_THUMB_SAVE = 16, ACT_MARKUP = 25, ACT_SHOW = 26 };

// ---------------------------------------------------------------------------------------------
// PNG in and out (GDI+ flat API; it ships without a C header)
// ---------------------------------------------------------------------------------------------

typedef struct { UINT32 version; void *debug_cb; BOOL no_thread; BOOL no_codecs; } AgGpStartup;
int WINAPI GdipCreateBitmapFromStream(IStream *s, void **bmp);
int WINAPI GdipCreateHBITMAPFromBitmap(void *bmp, HBITMAP *out, DWORD background);
int WINAPI GdipGetImageWidth(void *img, UINT *w);
int WINAPI GdipGetImageHeight(void *img, UINT *h);
int WINAPI GdipCreateFromHDC(HDC dc, void **g);
int WINAPI GdipDeleteGraphics(void *g);
int WINAPI GdipSetSmoothingMode(void *g, int mode);
int WINAPI GdipSetPixelOffsetMode(void *g, int mode);
int WINAPI GdipCreatePen1(DWORD argb, float width, int unit, void **pen);
int WINAPI GdipSetPenLineCap197819(void *pen, int start, int end, int dash);
int WINAPI GdipSetPenLineJoin(void *pen, int join);
int WINAPI GdipDeletePen(void *pen);
int WINAPI GdipCreatePath(int fill, void **path);
int WINAPI GdipDeletePath(void *path);
int WINAPI GdipStartPathFigure(void *path);
int WINAPI GdipClosePathFigure(void *path);
int WINAPI GdipAddPathLine(void *path, float x1, float y1, float x2, float y2);
int WINAPI GdipAddPathBezier(void *path, float x1, float y1, float x2, float y2, float x3, float y3, float x4, float y4);
int WINAPI GdipDrawPath(void *g, void *pen, void *path);

static int ag_gdiplus(void) {
    static ULONG_PTR token;
    if (token) return 1;
    AgGpStartup in = { 1, NULL, FALSE, FALSE };
    if (GdiplusStartup(&token, &in, NULL) != 0) { token = 0; return 0; }
    return 1;
}

// Writes a bitmap as a PNG file. 0 on success.
static int ag_save_png(HBITMAP bmp, const wchar_t *path) {
    static const CLSID png = { 0x557CF406, 0x1A04, 0x11D3, { 0x9A, 0x73, 0x00, 0x00, 0xF8, 0x1E, 0xF3, 0x2E } };
    if (!ag_gdiplus()) return 1;
    void *img = NULL;
    if (GdipCreateBitmapFromHBITMAP(bmp, NULL, &img) != 0 || !img) return 1;
    int rc = GdipSaveImageToFile(img, path, &png, NULL);
    GdipDisposeImage(img);
    return rc == 0 ? 0 : 1;
}

int rd_save_png(HBITMAP bmp, const wchar_t *path) { return ag_save_png(bmp, path); }

// PNG bytes as a bitmap, with its size. NULL when it cannot be read.
static HBITMAP ag_load_png(const uint8_t *png, size_t len, int *w, int *h) {
    if (!ag_gdiplus()) return NULL;
    IStream *s = SHCreateMemStream(png, (UINT)len);
    if (!s) return NULL;
    void *img = NULL;
    HBITMAP out = NULL;
    if (GdipCreateBitmapFromStream(s, &img) == 0 && img) {
        UINT iw = 0, ih = 0;
        GdipGetImageWidth(img, &iw); GdipGetImageHeight(img, &ih);
        if (iw && ih && GdipCreateHBITMAPFromBitmap(img, &out, 0xFF101114) == 0) { *w = (int)iw; *h = (int)ih; }
        else out = NULL;
        GdipDisposeImage(img);
    }
    IStream_Release(s);
    return out;
}

static HBITMAP ag_dib(int w, int h) {
    BITMAPINFO bi = {0};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    void *p = NULL;
    return CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &p, NULL, 0);
}

static int ag_env(const char *name, wchar_t *out, DWORD cap) {
    wchar_t wname[64];
    MultiByteToWideChar(CP_UTF8, 0, name, -1, wname, 64);
    DWORD n = GetEnvironmentVariableW(wname, out, cap);
    return n > 0 && n < cap;
}

static double ag_scale_at(POINT p) {
    HMONITOR m = MonitorFromPoint(p, MONITOR_DEFAULTTOPRIMARY);
    UINT dx = 96, dy = 96;
    HMODULE shcore = LoadLibraryW(L"shcore.dll");
    if (shcore) {
        typedef HRESULT (WINAPI *GetDpi)(HMONITOR, int, UINT *, UINT *);
        GetDpi f = (GetDpi)(void *)GetProcAddress(shcore, "GetDpiForMonitor");
        if (f) f(m, 0, &dx, &dy);
    }
    return dx / 96.0;
}

// ---------------------------------------------------------------------------------------------
// The agent request: what it said, and what Redeye sees of the caller
// ---------------------------------------------------------------------------------------------

static struct {
    wchar_t agent[96], want[256], reason[384], session[128];
    int active, seen;
    const wchar_t *footer;         // the card's last line; NULL for the picker's wording
} g_rq;

static void rq_take(wchar_t *dst, int cap, const uint8_t *p, size_t n) {
    dst[0] = 0;
    if (!p || !n) return;
    wchar_t *w = rd_wide(p, n);
    if (w) { lstrcpynW(dst, w, cap); free(w); }
}

// Called before the overlay opens. All empty: an ordinary capture, no card.
void redeye_overlay_request(const uint8_t *a, size_t an, const uint8_t *w, size_t wn,
                            const uint8_t *r, size_t rn, const uint8_t *s, size_t sn) {
    rq_take(g_rq.agent, 96, a, an);
    rq_take(g_rq.want, 256, w, wn);
    rq_take(g_rq.reason, 384, r, rn);
    rq_take(g_rq.session, 128, s, sn);
    g_rq.active = g_rq.agent[0] || g_rq.want[0] || g_rq.reason[0] || g_rq.session[0];
}

int rd_request_active(void) { return g_rq.active; }

// The chain of programs that started this one, nearest first.
static void rq_chain(wchar_t *out, size_t cap) {
    out[0] = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) { lstrcpynW(out, T("unknown"), (int)cap); return; }
    DWORD pid = GetCurrentProcessId();
    wchar_t last[MAX_PATH] = L"";
    int count = 0;
    for (int hop = 0; hop < 8; hop++) {
        PROCESSENTRY32W e = { sizeof(e) };
        DWORD parent = 0;
        int found = 0;
        if (Process32FirstW(snap, &e)) do {
            if (e.th32ProcessID == pid) { parent = e.th32ParentProcessID; found = 1; break; }
        } while (Process32NextW(snap, &e));
        if (!found || parent == 0 || parent == 4 || parent == pid) break;
        PROCESSENTRY32W pe = { sizeof(pe) };
        wchar_t name[MAX_PATH] = L"";
        if (Process32FirstW(snap, &pe)) do {
            if (pe.th32ProcessID == parent) { lstrcpynW(name, pe.szExeFile, MAX_PATH); break; }
        } while (Process32NextW(snap, &pe));
        if (!name[0]) break;                      // the parent has exited
        wchar_t *dot = wcsrchr(name, L'.');
        if (dot && !_wcsicmp(dot, L".exe")) *dot = 0;
        if (_wcsicmp(name, last)) {
            if (count && wcslen(out) + 6 < cap) wcscat(out, L"  \x2039  ");
            if (wcslen(out) + wcslen(name) + 1 < cap) wcscat(out, name);
            lstrcpynW(last, name, MAX_PATH);
            count++;
        }
        pid = parent;
    }
    CloseHandle(snap);
    if (!count) lstrcpynW(out, T("unknown"), (int)cap);
}

// The folder the request runs in, with ~ for the user's profile folder.
static void rq_folder(wchar_t *out, size_t cap) {
    wchar_t dir[MAX_PATH * 2] = L"", home[MAX_PATH] = L"";
    GetCurrentDirectoryW(MAX_PATH * 2, dir);
    if (ag_env("USERPROFILE", home, MAX_PATH)) {
        size_t n = wcslen(home);
        if (n && !_wcsnicmp(dir, home, n) && (dir[n] == 0 || dir[n] == L'\\')) {
            _snwprintf(out, cap, L"~%ls", dir + n);
            out[cap - 1] = 0;
            return;
        }
    }
    lstrcpynW(out, dir, (int)cap);
}

// "chain\nfolder" for the log. Returns the length, or -1 when it does not fit.
int64_t redeye_caller(uint8_t *out, size_t cap) {
    wchar_t chain[512], dir[MAX_PATH * 2], both[1200];
    rq_chain(chain, 512);
    rq_folder(dir, MAX_PATH * 2);
    _snwprintf(both, 1200, L"%ls\n%ls", chain, dir);
    both[1199] = 0;
    int need = WideCharToMultiByte(CP_UTF8, 0, both, -1, NULL, 0, NULL, NULL) - 1;
    if (need < 0 || (size_t)need > cap) return -1;
    WideCharToMultiByte(CP_UTF8, 0, both, (int)wcslen(both), (char *)out, (int)cap, NULL, NULL);
    return need;
}

// ---------------------------------------------------------------------------------------------
// The request card
// ---------------------------------------------------------------------------------------------

static struct { double s; HFONT eyebrow, who, want, label, body, mono, note, foot, btn; } g_cf;

static void card_fonts(double s) {
    if (g_cf.eyebrow && g_cf.s == s) return;
    if (g_cf.eyebrow) {
        HFONT *all[] = { &g_cf.eyebrow, &g_cf.who, &g_cf.want, &g_cf.label, &g_cf.body, &g_cf.mono, &g_cf.note, &g_cf.foot, &g_cf.btn };
        for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) DeleteObject(*all[i]);
    }
    g_cf.s = s;
    #define AG_FONT(size, weight, face) CreateFontW(-(int)((size) * s + 0.5), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, face)
    g_cf.eyebrow = AG_FONT(10, FW_SEMIBOLD, L"Segoe UI");
    g_cf.who = AG_FONT(13, FW_NORMAL, L"Segoe UI");
    g_cf.want = AG_FONT(15, FW_SEMIBOLD, L"Segoe UI");
    g_cf.label = AG_FONT(11, FW_NORMAL, L"Segoe UI");
    g_cf.body = AG_FONT(13, FW_NORMAL, L"Segoe UI");
    g_cf.mono = AG_FONT(11, FW_NORMAL, L"Consolas");
    g_cf.note = AG_FONT(10, FW_NORMAL, L"Segoe UI");
    g_cf.foot = AG_FONT(12, FW_MEDIUM, L"Segoe UI");
    g_cf.btn = AG_FONT(13, FW_MEDIUM, L"Segoe UI");
    #undef AG_FONT
}

// Measures a piece of text and draws it when asked. Returns the height it takes, at most `maxh`.
static int card_text(HDC dc, HFONT f, COLORREF c, const wchar_t *t, int x, int y, int w, int maxh, int wrap, int draw) {
    HGDIOBJ old = SelectObject(dc, f);
    UINT flags = DT_NOPREFIX | (wrap ? DT_WORDBREAK | DT_EDITCONTROL : DT_SINGLELINE);
    RECT m = { x, y, x + w, y + maxh };
    DrawTextW(dc, t, -1, &m, flags | DT_CALCRECT);
    int h = m.bottom - m.top;
    if (h > maxh) h = maxh;
    if (draw) {
        RECT r = { x, y, x + w, y + h };
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, c);
        DrawTextW(dc, t, -1, &r, flags | DT_END_ELLIPSIS);
    }
    SelectObject(dc, old);
    return h;
}

static int card_width_of(HDC dc, HFONT f, const wchar_t *t) {
    HGDIOBJ old = SelectObject(dc, f);
    SIZE sz = {0};
    GetTextExtentPoint32W(dc, t, (int)wcslen(t), &sz);
    SelectObject(dc, old);
    return sz.cx;
}

static int card_width(double s) { return (int)(340 * s + 0.5); }

// Lays the card out at (ox, oy); draws it when `draw` is set. Returns its height.
static int card_layout(HDC dc, int ox, int oy, double s, int draw) {
    card_fonts(s);
    #define P(v) ((int)((v) * s + 0.5))
    const COLORREF white = RGB(255, 255, 255), soft = RGB(0xB8, 0xBD, 0xC7), dim = RGB(0x80, 0x85, 0x91);
    int pad = P(16), w = card_width(s), inner = w - 2 * pad, x = ox + pad, y = oy + pad;

    y += card_text(dc, g_cf.eyebrow, C_RED, T("SCREENSHOT REQUEST"), x, y, inner, P(16), 0, draw) + P(6);
    wchar_t line[200];
    // "%@ wants to see" is the key the Mac uses; the name goes where the %@ is.
    const wchar_t *wants = T("%@ wants to see"), *who = g_rq.agent[0] ? g_rq.agent : T("A program");
    const wchar_t *mark = wcsstr(wants, L"%@");
    if (mark) _snwprintf(line, 200, L"%.*ls%ls%ls", (int)(mark - wants), wants, who, mark + 2);
    else _snwprintf(line, 200, L"%ls %ls", who, wants);
    line[199] = 0;
    y += card_text(dc, g_cf.who, soft, line, x, y, inner, P(20), 0, draw) + P(3);
    y += card_text(dc, g_cf.want, white, g_rq.want[0] ? g_rq.want : T("part of your screen (it did not say what)"),
                   x, y, inner, P(64), 1, draw) + P(12);

    y += card_text(dc, g_cf.label, dim, T("Why"), x, y, inner, P(16), 0, draw) + P(3);
    y += card_text(dc, g_cf.body, g_rq.reason[0] ? white : soft, g_rq.reason[0] ? g_rq.reason : T("No reason given"),
                   x, y, inner, P(72), 1, draw) + P(12);

    if (draw) fill(dc, x, y, inner, 1, RGB(0x2A, 0x2D, 0x33));
    y += P(11);

    wchar_t chain[512], dir[MAX_PATH * 2];
    rq_chain(chain, 512);
    rq_folder(dir, MAX_PATH * 2);
    const wchar_t *rows[3][2] = {
        { T("Started by"), chain }, { T("Folder"), dir }, { T("Session"), g_rq.session[0] ? g_rq.session : T("not given") },
    };
    // The label column is as wide as the longest label in this language.
    int col = P(66);
    for (int i = 0; i < 3; i++) {
        int lw = card_width_of(dc, g_cf.label, rows[i][0]);
        if (lw > col) col = lw;
    }
    if (col > inner / 2) col = inner / 2;
    col += P(12);
    for (int i = 0; i < 3; i++) {
        card_text(dc, g_cf.label, dim, rows[i][0], x, y, col - P(4), P(16), 0, draw);
        y += card_text(dc, g_cf.mono, soft, rows[i][1], x + col, y, inner - col, P(16), 0, draw) + P(5);
    }
    y += P(3);
    y += card_text(dc, g_cf.note, dim, T("Agent, request and session are what it says. Started by and folder are what Redeye sees."),
                   x, y, inner, P(56), 1, draw) + P(12);

    if (draw) fill(dc, x, y, inner, 1, RGB(0x2A, 0x2D, 0x33));
    y += P(10);
    y += card_text(dc, g_cf.foot, white, g_rq.footer ? g_rq.footer : T("Drag or click to share only that.  Esc to refuse."),
                   x, y, inner, P(54), 1, draw) + pad;
    #undef P
    return y - oy;
}

static void card_paint(HDC dc, int x, int y, double s) {
    int w = card_width(s), h = card_layout(dc, x, y, s, 0), r = (int)(10 * s + 0.5);
    HBRUSH b = CreateSolidBrush(C_BG);
    HPEN p = CreatePen(PS_SOLID, 1, C_LINE);
    HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, p);
    RoundRect(dc, x, y, x + w, y + h, r * 2, r * 2);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(b); DeleteObject(p);
    card_layout(dc, x, y, s, 1);
}

// Draws the card beside the pointer in the capture overlay: on the side the magnifier is not
// using, kept on screen. `loupe_right` says the magnifier sits (or would sit) right of the pointer.
void rd_request_draw(HDC dc, int bw, int bh, int px0, int py0, int loupe_right, double s) {
    if (!g_rq.active) return;
    int gap = (int)(24 * s + 0.5), w = card_width(s), h = card_layout(dc, 0, 0, s, 0);
    int x = loupe_right ? px0 - gap - w : px0 + gap;
    if (x < 8) x = px0 + gap;
    if (x + w > bw - 8) x = px0 - gap - w;
    if (x < 8) x = 8;
    int y = py0 + gap;
    if (y + h > bh - 8) y = py0 - gap - h;
    if (y < 8) y = 8;
    card_paint(dc, x, y, s);
    g_rq.seen = 1;
}

// Renders something Redeye draws into a PNG file: `paint` gets a bitmap of w x h to fill.
static int ag_render_png(int w, int h, const wchar_t *path, void (*paint)(HDC dc, int w, int h, void *user), void *user) {
    HBITMAP bmp = ag_dib(w, h);
    HDC dc = CreateCompatibleDC(NULL);
    if (!bmp || !dc) return 1;
    HGDIOBJ old = SelectObject(dc, bmp);
    paint(dc, w, h, user);
    GdiFlush();
    SelectObject(dc, old);
    DeleteDC(dc);
    int rc = ag_save_png(bmp, path);
    DeleteObject(bmp);
    return rc;
}

static void snap_card(HDC dc, int w, int h, void *user) {
    double s = *(double *)user;
    fill(dc, 0, 0, w, h, RGB(0x5C, 0x61, 0x6B));
    card_paint(dc, (int)(24 * s), (int)(24 * s), s);
}

// Test aid: the card alone, as a PNG. 0 on success.
int32_t redeye_request_snapshot(const uint8_t *path, size_t n) {
    rd_init();
    wchar_t *p = rd_wide(path, n);
    if (!p) return 1;
    double s = 2.0;
    HDC probe = CreateCompatibleDC(NULL);
    int h = card_layout(probe, 0, 0, s, 0);
    DeleteDC(probe);
    int rc = ag_render_png(card_width(s) + (int)(48 * s), h + (int)(48 * s), p, snap_card, &s);
    free(p);
    return rc;
}

// ---------------------------------------------------------------------------------------------
// The corner windows: the previews after a capture, and the confirm step of an agent request
// ---------------------------------------------------------------------------------------------

enum { TB_SAVE = 1, TB_REVEAL, TB_MARKUP, TB_CLOSE, TB_SHARE, TB_CANCEL };
typedef struct { int id, main; RECT r; const wchar_t *label; } ThumbButton;    // the label of an icon is its tooltip

// One corner window. The shot is kept as its PNG, and as a picture no larger than it is shown: a
// preview can stay for hours, and a whole screen takes tens of megabytes.
typedef struct {
    uint32_t number;               // names it in the action queue; 0 for the confirm step
    HWND wnd;
    double s;                      // pixels per point
    int x, y, w, h;
    int confirm;                   // the two-button form
    wchar_t *saved;                // the file the shot was already written to, or NULL
    int shown;
    uint8_t *png;
    size_t len;
    HBITMAP img;
    int iw, ih;
    ThumbButton b[3];
    int nb, pressed, hover;
    int img_down;                  // a press on the picture, which may become a drag
    POINT down_at;
    wchar_t file[MAX_PATH * 2];    // the shot as a temporary PNG, written when a drag starts
    wchar_t display[CCHDEVICENAME];
    RECT room;                     // that display without its taskbar
} Thumb;

static Thumb **g_thumbs;           // oldest first
static int g_thumbs_n, g_thumbs_cap;
static uint32_t g_thumb_number, g_thumb_current;
static int g_hide_shot, g_hide_scroll;   // off the screen for a shot; how many scrolling captures run
static int g_answer;               // the confirm step: -1 waiting, 1 share, 0 cancel
static double g_card_s = 1;        // the scale of the request above it

static Thumb *thumb_find(uint32_t number) {
    for (int i = 0; number && i < g_thumbs_n; i++) if (g_thumbs[i]->number == number) return g_thumbs[i];
    return NULL;
}

// Makes this the preview that thumb_save, thumb_png and thumb_close are about. 0 when it is gone.
static int thumb_current(uint32_t number) {
    if (!thumb_find(number)) return 0;
    g_thumb_current = number;
    return 1;
}

int32_t redeye_thumb_count(void) { return g_thumbs_n; }

// The shot in the preview that was acted on, for the mark-up editor. Writes it when it fits;
// returns its length.
int64_t redeye_thumb_png(uint8_t *out, size_t cap) {
    Thumb *t = thumb_find(g_thumb_current);
    if (!t) return 0;
    if (t->len <= cap) memcpy(out, t->png, t->len);
    return (int64_t)t->len;
}

static int tpx(const Thumb *t, double v) { return (int)(v * t->s + 0.5); }

static RECT thumb_well(const Thumb *t) {
    RECT r = { tpx(t, 12), tpx(t, 12), t->w - tpx(t, 12), t->h - tpx(t, 12) - tpx(t, 44) };
    return r;
}

static int thumb_icon(int id) { return id != TB_SHARE && id != TB_CANCEL; }

// An icon in the middle of a button, as strokes of about 1.5 points. Its outer edges fall between pixels, so
// that they are sharp at every scale.
typedef struct { void *path; double s, pen, cx, cy; } Icon;

static float icon_edge(const Icon *c, double mid, double d) {
    double out = floor(mid + fabs(d) * c->s + c->pen / 2 + 0.5) - mid - c->pen / 2;
    return (float)(mid + (d < 0 ? -out : out));
}

// One stroke through points given from the middle, in points, with corners of radius `round`.
static void icon_stroke(const Icon *c, const double (*p)[2], int n, double round, int closed, int snap) {
    float x[8], y[8];
    for (int i = 0; i < n; i++) {
        x[i] = snap && p[i][0] != 0 ? icon_edge(c, c->cx, p[i][0]) : (float)(c->cx + p[i][0] * c->s);
        y[i] = snap ? icon_edge(c, c->cy, p[i][1]) : (float)(c->cy + p[i][1] * c->s);
    }
    GdipStartPathFigure(c->path);
    float px = x[0], py = y[0];                             // where the stroke is now
    if (closed) { px = (x[0] + x[1]) / 2; py = (y[0] + y[1]) / 2; }
    float x0 = px, y0 = py;
    for (int k = 1; k <= (closed ? n : n - 1); k++) {
        int i = k % n, j = (k + 1) % n;
        if (!closed && k == n - 1) { GdipAddPathLine(c->path, px, py, x[i], y[i]); break; }
        double ax = px - x[i], ay = py - y[i], bx = x[j] - x[i], by = y[j] - y[i], a = hypot(ax, ay), b = hypot(bx, by), q = round * c->s;
        if (q > a) q = a;
        if (q > b / 2) q = b / 2;
        if (a < 0.01 || b < 0.01) continue;
        float ex = (float)(x[i] + ax / a * q), ey = (float)(y[i] + ay / a * q), fx = (float)(x[i] + bx / b * q), fy = (float)(y[i] + by / b * q);
        GdipAddPathLine(c->path, px, py, ex, ey);
        if (q > 0) GdipAddPathBezier(c->path, ex, ey, ex + (x[i] - ex) * 0.55f, ey + (y[i] - ey) * 0.55f, fx + (x[i] - fx) * 0.55f, fy + (y[i] - fy) * 0.55f, fx, fy);
        px = fx; py = fy;
    }
    if (closed) { GdipAddPathLine(c->path, px, py, x0, y0); GdipClosePathFigure(c->path); }
}

static void icon_draw(HDC dc, int id, RECT r, double s) {
    #define ICON(round, closed, snap, ...) do { static const double p[][2] = { __VA_ARGS__ }; icon_stroke(&c, p, (int)(sizeof(p) / sizeof(p[0])), round, closed, snap); } while (0)
    if (!ag_gdiplus()) return;
    Icon c = { NULL, s, floor(1.5 * s + 0.5), (r.left + r.right) / 2.0, (r.top + r.bottom) / 2.0 };
    if (s < 1.2) c.pen = 1.7 * s;                            // GDI+ draws a pen of 1.5 pixels as thin as one of 1
    else if (c.cx - c.pen / 2 != floor(c.cx - c.pen / 2)) c.cx -= 0.5;       // the upright line of the arrow
    void *g = NULL, *pen = NULL;
    if (GdipCreateFromHDC(dc, &g) != 0 || !g) return;
    if (GdipCreatePen1(0xFFFFFFFF, (float)c.pen, 2 /* pixels */, &pen) == 0 && GdipCreatePath(0, &c.path) == 0) {
        GdipSetSmoothingMode(g, 4 /* anti-aliased */);
        GdipSetPixelOffsetMode(g, 4 /* half: whole numbers lie between pixels */);
        GdipSetPenLineCap197819(pen, 2, 2, 0);              // round ends and corners
        GdipSetPenLineJoin(pen, 2);
        switch (id) {
        case TB_SAVE:
            ICON(0, 0, 0, { 0, -6.5 }, { 0, 2 });
            ICON(0, 0, 0, { -3.25, -1.25 }, { 0, 2 }, { 3.25, -1.25 });
            ICON(1.75, 0, 1, { -6, 2 }, { -6, 5.75 }, { 6, 5.75 }, { 6, 2 });
            break;
        case TB_REVEAL:
            ICON(1.25, 1, 1, { -6.5, -5 }, { -1.75, -5 }, { 0.01, -3 }, { 6.5, -3 }, { 6.5, 5 }, { -6.5, 5 });
            break;
        case TB_MARKUP:
            ICON(0, 1, 0, { -5.75, 5.75 }, { -4.75, 2.25 }, { 3, -5.5 }, { 5.5, -3 }, { -2.25, 4.75 });
            ICON(0, 0, 0, { 0.9, -3.4 }, { 3.4, -0.9 });
            break;
        case TB_CLOSE:
            ICON(0, 0, 0, { -4.5, -4.5 }, { 4.5, 4.5 });
            ICON(0, 0, 0, { 4.5, -4.5 }, { -4.5, 4.5 });
            break;
        }
        GdipDrawPath(g, pen, c.path);
    }
    if (c.path) GdipDeletePath(c.path);
    if (pen) GdipDeletePen(pen);
    GdipDeleteGraphics(g);
    #undef ICON
}

static void thumb_paint(HDC dc, int w, int h, void *user) {
    Thumb *t = (Thumb *)user;
    card_fonts(t->s);
    fill(dc, 0, 0, w, h, C_BG);
    // A hairline, for the snapshot and for Windows 10, where the system draws no rounded border.
    HPEN pen = CreatePen(PS_SOLID, 1, C_LINE);
    HGDIOBJ op = SelectObject(dc, pen), ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Rectangle(dc, 0, 0, w, h);
    SelectObject(dc, op); SelectObject(dc, ob);
    DeleteObject(pen);

    RECT well = thumb_well(t);
    fill(dc, well.left, well.top, well.right - well.left, well.bottom - well.top, C_INK);
    if (t->img) {
        int ww = well.right - well.left, wh = well.bottom - well.top;
        double k = (double)ww / t->iw;
        if ((double)wh / t->ih < k) k = (double)wh / t->ih;
        if (k > 1.0) k = 1.0;
        int dw = (int)(t->iw * k + 0.5), dh = (int)(t->ih * k + 0.5);
        if (dw < 1) dw = 1;
        if (dh < 1) dh = 1;
        HDC src = CreateCompatibleDC(dc);
        HGDIOBJ old = SelectObject(src, t->img);
        SetStretchBltMode(dc, HALFTONE);
        SetBrushOrgEx(dc, 0, 0, NULL);
        StretchBlt(dc, well.left + (ww - dw) / 2, well.top + (wh - dh) / 2, dw, dh, src, 0, 0, t->iw, t->ih, SRCCOPY);
        SelectObject(src, old);
        DeleteDC(src);
    }
    for (int i = 0; i < t->nb; i++) {
        ThumbButton *b = &t->b[i];
        int down = t->pressed == i + 1 && t->hover == i + 1;
        COLORREF face = b->main ? (down ? RGB(0xA9, 0x2B, 0x30) : C_REDFILL) : (down ? RGB(0x2A, 0x2D, 0x33) : RGB(0x1E, 0x20, 0x24));
        HBRUSH br = CreateSolidBrush(face);
        HPEN bp = CreatePen(PS_SOLID, 1, b->main ? face : C_LINE);
        HGDIOBJ o1 = SelectObject(dc, br), o2 = SelectObject(dc, bp);
        RoundRect(dc, b->r.left, b->r.top, b->r.right, b->r.bottom, tpx(t, 10), tpx(t, 10));
        SelectObject(dc, o1); SelectObject(dc, o2);
        DeleteObject(br); DeleteObject(bp);
        if (thumb_icon(b->id)) { icon_draw(dc, b->id, b->r, t->s); continue; }
        HGDIOBJ of = SelectObject(dc, g_cf.btn);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        RECT r = b->r;
        DrawTextW(dc, b->label, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(dc, of);
    }
}

static int thumb_hit(const Thumb *t, int x, int y) {
    POINT p = { x, y };
    for (int i = 0; i < t->nb; i++) if (PtInRect(&t->b[i].r, p)) return i + 1;
    return 0;
}

// The words of an icon, above it, once the pointer has rested there. A window of our own: the system's has a
// shadow, which would be in a shot.
enum { TIMER_TIP = 1, TIMER_TIP_END = 2 };
static HWND g_tip;
static Thumb *g_tip_for;

static void tip_paint(HDC dc, int w, int h, void *user) {
    Thumb *t = (Thumb *)user;
    wchar_t words[256];
    GetWindowTextW(g_tip, words, 256);
    card_fonts(t->s);
    fill(dc, 0, 0, w, h, C_LINE);
    fill(dc, 1, 1, w - 2, h - 2, RGB(0x1E, 0x20, 0x24));
    HGDIOBJ of = SelectObject(dc, g_cf.foot);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    RECT r = { 0, 0, w, h };
    DrawTextW(dc, words, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dc, of);
}

static LRESULT CALLBACK tip_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        RECT c; GetClientRect(w, &c);
        if (g_tip_for) tip_paint(dc, c.right, c.bottom, g_tip_for);
        EndPaint(w, &ps);
        return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

// Takes the words of `t` away, and any that were about to come. Returns 1 when they were on the screen.
static int tip_hide(Thumb *t) {
    if (t->wnd) { KillTimer(t->wnd, TIMER_TIP); KillTimer(t->wnd, TIMER_TIP_END); }
    if (g_tip_for != t) return 0;
    g_tip_for = NULL;
    HWND w = g_tip;
    g_tip = NULL;
    if (w) DestroyWindow(w);
    return w != NULL;
}

static void tip_show(Thumb *t) {
    KillTimer(t->wnd, TIMER_TIP);
    if (t->confirm || !t->shown || !t->hover || t->pressed || t->img_down) return;
    if (g_tip_for) tip_hide(g_tip_for);
    const ThumbButton *b = &t->b[t->hover - 1];
    static int registered;
    if (!registered) {
        WNDCLASSW wc = {0};
        wc.lpfnWndProc = tip_proc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.lpszClassName = L"RedeyeTip";
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        RegisterClassW(&wc);
        registered = 1;
    }
    card_fonts(t->s);
    HDC dc = GetDC(NULL);
    int w = card_width_of(dc, g_cf.foot, b->label) + tpx(t, 16), h = tpx(t, 24);
    ReleaseDC(NULL, dc);
    int x = t->x + b->r.left, y = t->y + b->r.top - tpx(t, 6) - h;
    if (x + w > t->room.right) x = t->room.right - w;
    if (x < t->room.left) x = t->room.left;
    g_tip = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT, L"RedeyeTip", b->label,
                            WS_POPUP, x, y, w, h, NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (!g_tip) return;
    g_tip_for = t;
    SetWindowDisplayAffinity(g_tip, 0x11 /* WDA_EXCLUDEFROMCAPTURE */);
    BOOL still = TRUE;
    DwmSetWindowAttribute(g_tip, DWMWA_TRANSITIONS_FORCEDISABLED, &still, sizeof(still));
    SetWindowPos(g_tip, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    SetTimer(t->wnd, TIMER_TIP_END, 8000, NULL);
}

// The pointer is on button `hit` now (0: on none).
static void thumb_hover(Thumb *t, int hit) {
    if (hit == t->hover) return;
    t->hover = hit;
    tip_hide(t);
    if (hit && !t->confirm && !t->pressed) SetTimer(t->wnd, TIMER_TIP, GetDoubleClickTime(), NULL);
    TRACKMOUSEEVENT leave = { sizeof(leave), TME_LEAVE, t->wnd, 0 };
    TrackMouseEvent(&leave);
    InvalidateRect(t->wnd, NULL, FALSE);
}

// The place of preview `i`: bottom left, then upward, then in columns to the right. When the display
// is full the last place is shared.
static POINT thumb_place(int i) {
    Thumb *t = g_thumbs[i];
    int edge = tpx(t, 20), gap = tpx(t, 10), wide = 0;
    int x = t->room.left + edge, y = t->room.bottom - edge - t->h;
    for (int j = 0; j < i; j++) {
        Thumb *o = g_thumbs[j];
        if (lstrcmpW(o->display, t->display)) continue;
        if (o->w > wide) wide = o->w;
        y -= t->h + gap;
        if (y >= t->room.top) continue;
        if (x + wide + gap + t->w > t->room.right) { y += t->h + gap; continue; }
        y = t->room.bottom - edge - t->h;
        x += wide + gap;
        wide = 0;
    }
    POINT p = { x, y };
    return p;
}

static void thumbs_lay_out(void) {
    int show = !g_hide_shot && !g_hide_scroll && GetEnvironmentVariableW(L"REDEYE_ONBOARD_HIDDEN", NULL, 0) == 0;
    for (int i = 0; i < g_thumbs_n; i++) {
        Thumb *t = g_thumbs[i];
        POINT p = thumb_place(i);
        if (p.x != t->x || p.y != t->y) tip_hide(t);
        // One that comes up goes in front of the others; one that only moves keeps its place among them.
        if (show && !t->shown) SetWindowPos(t->wnd, HWND_TOPMOST, p.x, p.y, t->w, t->h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        else if (p.x != t->x || p.y != t->y) SetWindowPos(t->wnd, NULL, p.x, p.y, t->w, t->h, SWP_NOZORDER | SWP_NOACTIVATE);
        t->x = p.x; t->y = p.y;
        if (show) t->shown = 1;
    }
}

static void thumbs_hide(void) {
    int any = 0;
    for (int i = 0; i < g_thumbs_n; i++) {
        Thumb *t = g_thumbs[i];
        any |= tip_hide(t);
        if (!t->shown) continue;
        ShowWindow(t->wnd, SW_HIDE);
        t->shown = 0;
        any = 1;
    }
    if (any) { DwmFlush(); DwmFlush(); }      // until they are off the screen, not only hidden
}

// 1 takes the previews off the screen while a shot is made, 0 brings them back.
void redeye_thumb_hide(int32_t on) {
    g_hide_shot = on != 0;
    if (on) thumbs_hide(); else thumbs_lay_out();
}

// The same for a scrolling capture in another process, of which more than one can be starting.
void rd_scroll_running(int on) {
    g_hide_scroll += on ? 1 : -1;
    if (g_hide_scroll < 0) g_hide_scroll = 0;
    if (on) thumbs_hide(); else thumbs_lay_out();
}

// The folder for the temporary file of a drag, with a trailing backslash. 0 when there is none.
static int thumb_dir(wchar_t dir[MAX_PATH + 16]) {
    wchar_t tmp[MAX_PATH + 1];
    DWORD n = GetTempPathW(MAX_PATH + 1, tmp);
    if (!n || n > MAX_PATH) return 0;
    _snwprintf(dir, MAX_PATH + 16, L"%lsRedeye\\", tmp);
    dir[MAX_PATH + 15] = 0;
    return 1;
}

// Deletes the temporary files of earlier drags. One that is still being read stays until next time.
static void thumb_sweep(void) {
    wchar_t dir[MAX_PATH + 16], p[MAX_PATH * 2];
    if (!thumb_dir(dir)) return;
    _snwprintf(p, MAX_PATH * 2, L"%lsShot *.png", dir);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(p, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        _snwprintf(p, MAX_PATH * 2, L"%ls%ls", dir, fd.cFileName);
        p[MAX_PATH * 2 - 1] = 0;
        DeleteFileW(p);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    RemoveDirectoryW(dir);
}

// Files of previews that are gone. A drop target may still be reading one, so they go a minute later.
typedef struct { wchar_t *path; ULONGLONG at; } OldFile;
static OldFile *g_old_files;
static int g_old_files_n;

static void file_later(const wchar_t *path) {
    OldFile *more = (OldFile *)realloc(g_old_files, (size_t)(g_old_files_n + 1) * sizeof(OldFile));
    if (!more) return;                         // the next start clears it away
    g_old_files = more;
    wchar_t *copy = _wcsdup(path);
    if (!copy) return;
    g_old_files[g_old_files_n].path = copy;
    g_old_files[g_old_files_n++].at = GetTickCount64() + THUMB_FILE_MS;
    if (g_msg) SetTimer(g_msg, TIMER_FILES, THUMB_FILE_MS, NULL);
}

static void files_tick(void) {
    int kept = 0;
    for (int i = 0; i < g_old_files_n; i++) {
        OldFile f = g_old_files[i];
        int gone = GetTickCount64() + 500 >= f.at && (DeleteFileW(f.path) || GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND);
        if (gone) free(f.path); else g_old_files[kept++] = f;
    }
    g_old_files_n = kept;
    if (!kept && g_msg) KillTimer(g_msg, TIMER_FILES);
}

static void thumb_free(Thumb *t) {
    if (!t) return;
    tip_hide(t);
    if (t->wnd) { SetWindowLongPtrW(t->wnd, GWLP_USERDATA, 0); DestroyWindow(t->wnd); }
    if (t->img) DeleteObject(t->img);
    if (t->file[0]) file_later(t->file);
    free(t->png);
    free(t->saved);
    free(t);
}

// How long the corner has to stay clear before Redeye looks for an update.
static UINT clear_after(void) {
    wchar_t t[4];
    return GetEnvironmentVariableW(L"REDEYE_UPDATE_URL", t, 4) || GetLastError() != ERROR_ENVVAR_NOT_FOUND ? 3000 : 20000;
}

// In another part of Redeye, which a restart would take away.
static int person_busy(void) { return rd_picking() || g_hide_scroll || g_settings || g_onboard; }

// The corner has been clear for a while. When the person is busy it asks again later.
void rd_corner_clear(void) {
    if (g_thumbs_n) return;
    if (person_busy()) { SetTimer(g_msg, TIMER_CLEAR, clear_after(), NULL); return; }
    if (g_restart_due) redeye_relaunch();
    else redeye_post_action(ACT_CLEAR, 1);
}

// Takes a preview away; the ones after it move up one place.
static void thumb_drop(uint32_t number) {
    for (int i = 0; i < g_thumbs_n; i++) {
        Thumb *t = g_thumbs[i];
        if (t->number != number) continue;
        memmove(g_thumbs + i, g_thumbs + i + 1, (size_t)(--g_thumbs_n - i) * sizeof(*g_thumbs));
        thumb_free(t);
        thumbs_lay_out();
        // The corner is clear: a good moment for an update, once it has stayed clear for a while.
        if (!g_thumbs_n && g_msg) SetTimer(g_msg, TIMER_CLEAR, clear_after(), NULL);
        return;
    }
}

// Opens the folder of a saved shot with the shot selected; only the folder when the file has been moved or
// deleted since, or cannot be selected. On a thread: Explorer or a network drive can take long to answer.
static DWORD WINAPI reveal(void *user) {
    wchar_t *file = (wchar_t *)user;
    HRESULT com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE), hr = E_FAIL;
    if (GetFileAttributesW(file) != INVALID_FILE_ATTRIBUTES) {
        PIDLIST_ABSOLUTE id = NULL;
        hr = SHParseDisplayName(file, NULL, &id, 0, NULL);
        if (SUCCEEDED(hr)) { hr = SHOpenFolderAndSelectItems(id, 0, NULL, 0); CoTaskMemFree(id); }
    }
    wchar_t *end = wcsrchr(file, L'\\');
    if (FAILED(hr) && end) {
        end[end > file && end[-1] == L':' ? 1 : 0] = 0;      // C:\ keeps its backslash
        ShellExecuteW(NULL, L"open", file, NULL, NULL, SW_SHOWNORMAL);
    }
    if (SUCCEEDED(com)) CoUninitialize();
    free(file);
    return 0;
}

static void thumb_reveal(Thumb *t) {
    wchar_t *file = t->saved ? _wcsdup(t->saved) : NULL;
    if (!file) return;
    DWORD shell = 0;
    if (GetWindowThreadProcessId(GetShellWindow(), &shell) && shell) AllowSetForegroundWindow(shell);     // its window may come to the front
    HANDLE th = CreateThread(NULL, 0, reveal, file, 0, NULL);
    if (th) CloseHandle(th); else free(file);
}

// The saved file as Windows writes paths, in full: the working directory can change. NULL when there is none.
static wchar_t *saved_path(const uint8_t *file, size_t len) {
    wchar_t *w = len ? rd_wide(file, len) : NULL;
    if (!w) return NULL;
    for (wchar_t *c = w; *c; c++) if (*c == L'/') *c = L'\\';
    DWORD need = GetFullPathNameW(w, 0, NULL, NULL);
    wchar_t *full = need ? (wchar_t *)calloc(need, sizeof(wchar_t)) : NULL;
    if (full && !GetFullPathNameW(w, need, full, NULL)) { free(full); full = NULL; }
    if (!full) return w;
    free(w);
    return full;
}

// What a button does. The preview may be gone afterwards.
static void thumb_act(Thumb *t, int id) {
    switch (id) {
    case TB_SAVE: redeye_post_action(ACT_THUMB_SAVE | t->number << 8, 0); break;    // the core saves, then closes it
    case TB_REVEAL: thumb_reveal(t); thumb_drop(t->number); break;
    case TB_MARKUP: redeye_post_action(ACT_MARKUP | t->number << 8, 0); break;      // the core opens the editor and closes this
    case TB_CLOSE: thumb_drop(t->number); break;
    case TB_SHARE: g_answer = 1; break;
    case TB_CANCEL: g_answer = 0; break;
    }
}

// Writes the shot as a file to drag. Only then: most shots are never dragged.
static int thumb_file(Thumb *t) {
    if (t->file[0] && GetFileAttributesW(t->file) != INVALID_FILE_ATTRIBUTES) return 1;
    wchar_t dir[MAX_PATH + 16];
    if (!thumb_dir(dir)) return 0;
    CreateDirectoryW(dir, NULL);
    SYSTEMTIME now;
    GetLocalTime(&now);
    HANDLE f = INVALID_HANDLE_VALUE;
    // Two previews dragged within one second: the second name gets a number.
    for (int i = 1; i < 100; i++) {
        wchar_t more[16] = L"";
        if (i > 1) _snwprintf(more, 16, L" (%d)", i);
        _snwprintf(t->file, MAX_PATH * 2, L"%lsShot %04u-%02u-%02u at %02u.%02u.%02u%ls.png", dir,
                   now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond, more);
        f = CreateFileW(t->file, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (f != INVALID_HANDLE_VALUE || GetLastError() != ERROR_FILE_EXISTS) break;
    }
    if (f == INVALID_HANDLE_VALUE) { t->file[0] = 0; return 0; }
    DWORD wrote = 0;
    int ok = WriteFile(f, t->png, (DWORD)t->len, &wrote, NULL) && wrote == t->len;
    CloseHandle(f);
    if (!ok) { DeleteFileW(t->file); t->file[0] = 0; }
    return ok;
}

// Drags the shot out as a file. Returns 1 when something took it. Messages are handled meanwhile, so
// the preview may be gone afterwards.
static int thumb_drag(Thumb *t) {
    if (!thumb_file(t)) return 0;
    OleInitialize(NULL);
    IShellItem *item = NULL;
    if (FAILED(SHCreateItemFromParsingName(t->file, NULL, &IID_IShellItem, (void **)&item)) || !item) return 0;
    IDataObject *data = NULL;
    int taken = 0;
    if (SUCCEEDED(IShellItem_BindToHandler(item, NULL, &BHID_DataObject, &IID_IDataObject, (void **)&data)) && data) {
        DWORD effect = DROPEFFECT_NONE;
        HRESULT hr = SHDoDragDrop(t->wnd, data, NULL, DROPEFFECT_COPY, &effect);
        taken = hr == DRAGDROP_S_DROP && effect != DROPEFFECT_NONE;
        IDataObject_Release(data);
    }
    IShellItem_Release(item);
    return taken;
}

// Whether the message being handled came from the person's own mouse, pen or finger. A posted message has no
// source, and one made with SendInput is marked as injected unless the program is an accessibility tool.
static int by_hand(void) {
    typedef struct { int device, origin; } Source;              // INPUT_MESSAGE_SOURCE, Windows 8 and later
    typedef BOOL (WINAPI *Ask)(Source *);
    static Ask ask;
    if (!ask) ask = (Ask)(void *)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetCurrentInputMessageSource");
    Source s = {0};
    return ask && ask(&s) && (s.origin == 1 /* IMO_HARDWARE */ || s.origin == 4 /* IMO_SYSTEM */);
}

static LRESULT CALLBACK thumb_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    Thumb *t = (Thumb *)GetWindowLongPtrW(w, GWLP_USERDATA);
    if (!t) return DefWindowProcW(w, msg, wp, lp);
    switch (msg) {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;          // a click here never takes the keyboard
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, t->w, t->h);
        HGDIOBJ old = SelectObject(mem, bmp);
        thumb_paint(mem, t->w, t->h, t);
        BitBlt(dc, 0, 0, t->w, t->h, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp); DeleteDC(mem);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        POINT p = { (short)LOWORD(lp), (short)HIWORD(lp) };
        t->pressed = t->hover = thumb_hit(t, p.x, p.y);
        // Sharing with an agent is the person's to say, so no program can press it for them.
        if (t->confirm && t->pressed && t->b[t->pressed - 1].id == TB_SHARE && !by_hand()) t->pressed = 0;
        RECT well = thumb_well(t);
        t->img_down = !t->pressed && !t->confirm && PtInRect(&well, p);
        t->down_at = p;
        tip_hide(t);
        SetCapture(w);
        InvalidateRect(w, NULL, FALSE);
        return 0;
    }
    case WM_MOUSEMOVE: {
        int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        if (t->img_down && (abs(x - t->down_at.x) > 4 || abs(y - t->down_at.y) > 4)) {
            uint32_t number = t->number;
            t->img_down = 0;
            ReleaseCapture();
            if (thumb_drag(t)) thumb_drop(number);        // dropped somewhere: its job is done
            return 0;
        }
        thumb_hover(t, thumb_hit(t, x, y));
        return 0;
    }
    case WM_MOUSELEAVE: thumb_hover(t, 0); return 0;
    case WM_TIMER:
        if (wp == TIMER_TIP) tip_show(t);
        else if (wp == TIMER_TIP_END) tip_hide(t);
        return 0;
    case WM_LBUTTONUP: {
        int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        int pressed = t->pressed;
        t->pressed = 0; t->img_down = 0;
        if (GetCapture() == w) ReleaseCapture();
        InvalidateRect(w, NULL, FALSE);
        if (pressed && t->confirm && t->b[pressed - 1].id == TB_SHARE && !by_hand()) return 0;
        if (pressed && thumb_hit(t, x, y) == pressed) thumb_act(t, t->b[pressed - 1].id);
        return 0;
    }
    case WM_CAPTURECHANGED:                               // hidden or interrupted while pressed
        t->pressed = 0; t->img_down = 0;
        InvalidateRect(w, NULL, FALSE);
        return 0;
    case WM_DPICHANGED:
        if (g_msg && !t->confirm) SetTimer(g_msg, TIMER_LAYOUT, 300, NULL);
        return 0;
    // For scripted tests: WM_APP + 3 with a button number (1 = the first) presses it, but never Share.
    case WM_APP + 3:
        if (wp >= 1 && (int)wp <= t->nb && t->b[wp - 1].id != TB_SHARE) thumb_act(t, t->b[wp - 1].id);
        return 0;
    case WM_CLOSE:
        if (t->confirm) g_answer = 0; else thumb_drop(t->number);
        return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

static LRESULT CALLBACK cardwin_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        RECT c; GetClientRect(w, &c);
        fill(dc, 0, 0, c.right, c.bottom, C_BG);
        card_layout(dc, 0, 0, g_card_s, 1);
        EndPaint(w, &ps);
        return 0;
    }
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    return DefWindowProcW(w, msg, wp, lp);
}

static void round_corners(HWND w) {
    int pref = 2;                                  // DWMWCP_ROUND
    DwmSetWindowAttribute(w, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &pref, sizeof(pref));
    COLORREF line = C_LINE;
    DwmSetWindowAttribute(w, 34 /* DWMWA_BORDER_COLOR */, &line, sizeof(line));
}

static void thumb_add(Thumb *t, int id, const wchar_t *label, int main, int w, int *left, int *right, int from_right) {
    int y = t->h - tpx(t, 12) - tpx(t, 28);
    ThumbButton *b = &t->b[t->nb++];
    b->id = id; b->main = main; b->label = label;
    if (from_right) { b->r.right = *right; b->r.left = *right - w; *right = b->r.left - tpx(t, 8); }
    else { b->r.left = *left; b->r.right = *left + w; *left = b->r.right + tpx(t, 8); }
    b->r.top = y; b->r.bottom = y + tpx(t, 28);
}

// The picture at the size it is shown, from the PNG. 0 when it cannot be read.
static int thumb_picture(Thumb *t) {
    int fw = 0, fh = 0;
    HBITMAP full = ag_load_png(t->png, t->len, &fw, &fh);
    if (!full) return 0;
    if (t->img) DeleteObject(t->img);
    t->img = full; t->iw = fw; t->ih = fh;
    RECT well = thumb_well(t);
    double k = (double)(well.right - well.left) / fw, kh = (double)(well.bottom - well.top) / fh;
    if (kh < k) k = kh;
    if (k >= 1.0) return 1;
    int w = (int)(fw * k + 0.5), h = (int)(fh * k + 0.5);
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    HDC dc = GetDC(NULL), from = CreateCompatibleDC(dc), to = CreateCompatibleDC(dc);
    BITMAPINFO bi = { { sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB, 0, 0, 0, 0, 0 }, { { 0 } } };
    void *bits = NULL;
    HBITMAP tiny = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (tiny) {
        HGDIOBJ of = SelectObject(from, full), ot = SelectObject(to, tiny);
        SetStretchBltMode(to, HALFTONE);
        SetBrushOrgEx(to, 0, 0, NULL);
        StretchBlt(to, 0, 0, w, h, from, 0, 0, fw, fh, SRCCOPY);
        SelectObject(from, of); SelectObject(to, ot);
        DeleteObject(full);
        t->img = tiny; t->iw = w; t->ih = h;
    }
    DeleteDC(from); DeleteDC(to);
    ReleaseDC(NULL, dc);
    return 1;
}

// Everything about a corner window that depends on the display's scale.
static int thumb_measure(Thumb *t, double s) {
    t->s = s;
    card_fonts(s);
    t->w = tpx(t, 272); t->h = tpx(t, 216);
    tip_hide(t);
    t->nb = 0; t->pressed = t->hover = 0; t->img_down = 0;
    int left = tpx(t, 12), right = t->w - tpx(t, 12);
    if (t->confirm) {
        // As wide as the words need in this language, never under 272.
        const wchar_t *yes = T("Share with Agent"), *no = T("Cancel");
        HDC dc = GetDC(NULL);
        int wy = card_width_of(dc, g_cf.btn, yes) + tpx(t, 24), wn = card_width_of(dc, g_cf.btn, no) + tpx(t, 24);
        ReleaseDC(NULL, dc);
        int need = tpx(t, 24) + wy + tpx(t, 8) + tpx(t, 12) + wn;       // margins, the gap, and air before the right-hand button
        if (need > t->w) { t->w = need; right = t->w - tpx(t, 12); }
        thumb_add(t, TB_SHARE, yes, 1, wy, &left, &right, 0);
        thumb_add(t, TB_CANCEL, no, 0, wn, &left, &right, 1);
    } else {
        int w = tpx(t, 40);
        thumb_add(t, t->saved ? TB_REVEAL : TB_SAVE, t->saved ? T("Show in Folder") : T("Save"), 1, w, &left, &right, 0);
        thumb_add(t, TB_MARKUP, T("Mark Up"), 0, w, &left, &right, 0);
        thumb_add(t, TB_CLOSE, T("Close the preview. The shot stays on the clipboard."), 0, w, &left, &right, 1);
    }
    return thumb_picture(t);
}

// Notes which display a corner window is on.
static void thumb_on_display(Thumb *t, HMONITOR m) {
    MONITORINFOEXW mi;
    memset(&mi, 0, sizeof(mi));
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(m, (MONITORINFO *)&mi)) return;
    t->room = mi.rcWork;
    lstrcpynW(t->display, mi.szDevice, CCHDEVICENAME);
}

// Makes a corner window for `png` on the display the pointer is on, not yet shown. NULL when the
// picture cannot be read. Takes over `saved`.
static Thumb *thumb_make(const uint8_t *png, size_t len, int confirm, wchar_t *saved) {
    rd_init();
    Thumb *t = len ? (Thumb *)calloc(1, sizeof(Thumb)) : NULL;
    if (!t) { free(saved); return NULL; }
    t->confirm = confirm;
    t->saved = saved;
    t->len = len;
    t->png = (uint8_t *)malloc(len);
    if (!t->png) { thumb_free(t); return NULL; }
    memcpy(t->png, png, len);

    POINT cur = {0, 0};
    GetCursorPos(&cur);
    thumb_on_display(t, MonitorFromPoint(cur, MONITOR_DEFAULTTOPRIMARY));
    // A sharp picture for the docs.
    double s = GetEnvironmentVariableW(L"REDEYE_THUMB_SNAPSHOT", NULL, 0) ? 2.0 : ag_scale_at(cur);
    if (!thumb_measure(t, s)) { thumb_free(t); return NULL; }

    static int registered;
    if (!registered) {
        WNDCLASSW wc = {0};
        wc.lpfnWndProc = thumb_proc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.lpszClassName = L"RedeyeThumb";
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        RegisterClassW(&wc);
        wc.lpfnWndProc = cardwin_proc;
        wc.lpszClassName = L"RedeyeCard";
        RegisterClassW(&wc);
        registered = 1;
    }
    // Bottom left, above the taskbar.
    t->x = t->room.left + tpx(t, 20);
    t->y = t->room.bottom - tpx(t, 20) - t->h;
    t->wnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"RedeyeThumb", L"Redeye Preview",
                             WS_POPUP, t->x, t->y, t->w, t->h, NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (!t->wnd) { thumb_free(t); return NULL; }
    // An earlier shot is never in a new one, whoever takes it: agents' requests run outside this process.
    SetWindowDisplayAffinity(t->wnd, 0x11 /* WDA_EXCLUDEFROMCAPTURE */);
    SetWindowLongPtrW(t->wnd, GWLP_USERDATA, (LONG_PTR)t);
    round_corners(t->wnd);
    BOOL still = TRUE;                                    // gone at once, not faded into the next shot
    DwmSetWindowAttribute(t->wnd, DWMWA_TRANSITIONS_FORCEDISABLED, &still, sizeof(still));
    return t;
}

typedef struct { const wchar_t *name; HMONITOR found; } DisplayNamed;

static BOOL CALLBACK display_named(HMONITOR m, HDC dc, LPRECT r, LPARAM user) {
    (void)dc; (void)r;
    DisplayNamed *d = (DisplayNamed *)user;
    MONITORINFOEXW mi;
    memset(&mi, 0, sizeof(mi));
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(m, (MONITORINFO *)&mi) || lstrcmpW(mi.szDevice, d->name)) return TRUE;
    d->found = m;
    return FALSE;
}

// A display went away or changed its size, scale or taskbar: a preview on one that is gone moves to
// the main display.
static void thumbs_displays_changed(void) {
    for (int i = 0; i < g_thumbs_n; i++) {
        Thumb *t = g_thumbs[i];
        DisplayNamed d = { t->display, NULL };
        EnumDisplayMonitors(NULL, NULL, display_named, (LPARAM)&d);
        POINT zero = {0, 0};
        if (!d.found) d.found = MonitorFromPoint(zero, MONITOR_DEFAULTTOPRIMARY);
        thumb_on_display(t, d.found);
        POINT in = { (t->room.left + t->room.right) / 2, (t->room.top + t->room.bottom) / 2 };
        double s = ag_scale_at(in);
        if (s == t->s) continue;
        thumb_measure(t, s);
        SetWindowPos(t->wnd, NULL, 0, 0, t->w, t->h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        InvalidateRect(t->wnd, NULL, FALSE);
    }
    thumbs_lay_out();
}

// REDEYE_THUMB_SNAPSHOT names a file: write what a corner window shows to it.
static void thumb_snapshot(Thumb *t) {
    wchar_t path[MAX_PATH * 2];
    if (ag_env("REDEYE_THUMB_SNAPSHOT", path, MAX_PATH * 2)) ag_render_png(t->w, t->h, path, thumb_paint, t);
}

// Shows the preview for a new shot, above the ones already there. `file` is where it was already
// written, if it was: the first button then shows it in its folder instead of saving again. It stays until
// it is closed, saved, marked up or dragged out.
void redeye_thumb_show(const uint8_t *png, size_t len, const uint8_t *file, size_t file_len) {
    if (g_thumbs_n == g_thumbs_cap) {
        int cap = g_thumbs_cap ? g_thumbs_cap * 2 : 8;
        Thumb **more = (Thumb **)realloc(g_thumbs, (size_t)cap * sizeof(*more));
        if (!more) return;
        g_thumbs = more; g_thumbs_cap = cap;
    }
    Thumb *t = thumb_make(png, len, 0, saved_path(file, file_len));
    if (!t) return;
    g_thumb_number = g_thumb_number % 0xFFFFFF + 1;       // what fits above the low byte of an action
    t->number = g_thumb_number;
    g_thumbs[g_thumbs_n++] = t;
    thumb_snapshot(t);
    thumbs_lay_out();
}

// Writes the shot that was acted on to `path`. 0 on success.
int32_t redeye_thumb_save(const uint8_t *path, size_t len) {
    Thumb *t = thumb_find(g_thumb_current);
    if (!t) return 1;
    wchar_t *w = rd_wide(path, len);
    if (!w) return 1;
    for (wchar_t *c = w; *c; c++) if (*c == L'/') *c = L'\\';
    HANDLE f = CreateFileW(w, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    if (f == INVALID_HANDLE_VALUE) return 1;
    DWORD wrote = 0;
    BOOL ok = WriteFile(f, t->png, (DWORD)t->len, &wrote, NULL) && wrote == t->len;
    CloseHandle(f);
    return ok ? 0 : 1;
}

void redeye_thumb_close(void) { thumb_drop(g_thumb_current); }

static void snap_cardwin(HDC dc, int w, int h, void *user) {
    (void)user;
    fill(dc, 0, 0, w, h, C_BG);
    card_layout(dc, 0, 0, g_card_s, 1);
}

// The last step of an agent request: the picked shot in the corner with two choices and nothing
// else. Blocks until the person chooses. 1 = share with the agent, 0 = cancel, -1 = it could not ask.
int32_t redeye_thumb_confirm(const uint8_t *png, size_t len, int32_t demo) {
    Thumb *t = thumb_make(png, len, 1, NULL);
    if (!t) return -1;
    // No picker came first (a window was asked for by name): the request card goes above, so
    // who is asking and why is on screen with the two choices.
    HWND card = NULL;
    if (g_rq.active && !g_rq.seen) {
        g_rq.footer = T("Nothing is shared until you choose below.");
        g_card_s = t->s;
        HDC dc = GetDC(NULL);
        int ch = card_layout(dc, 0, 0, t->s, 0);
        ReleaseDC(NULL, dc);
        // Above the picture, or beside it on a low display. Nobody is asked to share without seeing who asks.
        int cw = card_width(t->s), cx = t->x, cy = t->y - tpx(t, 10) - ch;
        if (cy < t->room.top) { cx = t->x + t->w + tpx(t, 10); cy = t->y + t->h - ch; }
        if (cy >= t->room.top && cx + cw <= t->room.right)
            card = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT, L"RedeyeCard",
                                   L"Redeye Request", WS_POPUP, cx, cy, cw, ch, NULL, NULL, GetModuleHandleW(NULL), NULL);
        if (!card) { thumb_free(t); return -1; }
        round_corners(card);
    }
    // The card goes to the same name plus ".card.png".
    if (demo) thumb_snapshot(t);
    wchar_t path[MAX_PATH * 2];
    if (demo && card && ag_env("REDEYE_THUMB_SNAPSHOT", path, MAX_PATH * 2 - 16)) {
        RECT c; GetClientRect(card, &c);
        wcscat(path, L".card.png");
        ag_render_png(c.right, c.bottom, path, snap_cardwin, NULL);
    }
    g_answer = -1;
    if (GetEnvironmentVariableW(L"REDEYE_ONBOARD_HIDDEN", NULL, 0) != 0) g_answer = 0;
    else {
        if (card) rd_show_quietly(card);
        rd_show_quietly(t->wnd);
    }
    while (g_answer < 0) {
        MSG m;
        BOOL got = GetMessageW(&m, NULL, 0, 0);
        if (got <= 0) { g_answer = 0; break; }
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    if (card) DestroyWindow(card);
    thumb_free(t);
    rd_pump(30);
    return g_answer;
}

// ---------------------------------------------------------------------------------------------
// Windows on screen, for the agent commands
// ---------------------------------------------------------------------------------------------

static wchar_t **g_never;          // app names never to capture
static int g_never_n;
static int g_never_lost;           // the list could not be kept whole: then nothing is captured for agents

// Names of apps to leave out of every later capture, one per line. Empty clears the list.
extern int redeye_agent_run;
void redeye_grab_exclude(const uint8_t *names, size_t n) {
    redeye_agent_run = 1;   // only agent requests set a never list
    g_never_n = 0;                     // what was there stays allocated: this is called once in a process
    g_never = NULL;
    g_never_lost = 0;
    wchar_t *all = n ? rd_wide(names, n) : NULL;
    size_t most = 1;
    for (wchar_t *c = all; c && *c; c++) most += *c == L'\n';
    g_never = all ? (wchar_t **)calloc(most, sizeof(*g_never)) : NULL;
    if (!g_never) { g_never_lost = n != 0; free(all); return; }
    for (wchar_t *line = all; line; ) {
        wchar_t *end = wcschr(line, L'\n');
        if (end) *end = 0;
        while (*line == L' ' || *line == L'\t') line++;
        size_t len = wcslen(line);
        while (len && (line[len - 1] == L' ' || line[len - 1] == L'\t' || line[len - 1] == L'\r')) line[--len] = 0;
        if (len) g_never[g_never_n++] = line;
        line = end ? end + 1 : NULL;
    }
}

// The entry of the never list that names this app, or NULL: by the name people see, which can be
// translated, or by its program file ("Signal", "signal.exe"). Capitals do not matter.
static const wchar_t *never_name(const wchar_t *app, const wchar_t *exe) {
    size_t n = wcslen(exe);
    if (n > 4 && !_wcsicmp(exe + n - 4, L".exe")) n -= 4;
    size_t an = wcslen(app);
    for (int i = 0; i < g_never_n; i++) {
        if (!_wcsicmp(g_never[i], app) || (an == 127 && !_wcsnicmp(g_never[i], app, an))) return g_never[i];    // cut at 127
        if (n && (!_wcsicmp(g_never[i], exe) || (!_wcsnicmp(g_never[i], exe, n) && !g_never[i][n]))) return g_never[i];
    }
    return NULL;
}

// The name people know a program by: the description in its file, else the file's name.
static void app_from_path(const wchar_t *path, wchar_t *out, int cap) {
    out[0] = 0;
    DWORD handle = 0, size = GetFileVersionInfoSizeW(path, &handle);
    if (size) {
        void *info = malloc(size);
        if (info && GetFileVersionInfoW(path, 0, size, info)) {
            struct { WORD lang, page; } *tr = NULL;
            UINT n = 0;
            if (VerQueryValueW(info, L"\\VarFileInfo\\Translation", (void **)&tr, &n) && n >= 4) {
                wchar_t key[64];
                _snwprintf(key, 64, L"\\StringFileInfo\\%04x%04x\\FileDescription", tr[0].lang, tr[0].page);
                wchar_t *desc = NULL;
                UINT dn = 0;
                if (VerQueryValueW(info, key, (void **)&desc, &dn) && desc && dn > 1) lstrcpynW(out, desc, cap);
            }
        }
        free(info);
    }
    size_t len = wcslen(out);
    while (len && out[len - 1] == L' ') out[--len] = 0;
    if (!out[0]) {
        const wchar_t *name = wcsrchr(path, L'\\');
        lstrcpynW(out, name ? name + 1 : path, cap);
        wchar_t *dot = wcsrchr(out, L'.');
        if (dot && !_wcsicmp(dot, L".exe")) *dot = 0;
    }
}

static BOOL CALLBACK find_guest(HWND child, LPARAM user) {
    DWORD *pids = (DWORD *)user;         // [0] the frame's process, [1] the app inside it
    DWORD pid = 0;
    GetWindowThreadProcessId(child, &pid);
    if (pid && pid != pids[0]) { pids[1] = pid; return FALSE; }
    return TRUE;
}

// The app a window belongs to. Store apps live inside a shared frame process; the app is the
// process of the window inside the frame. `exe` gets the program's file name.
static void window_app(HWND w, wchar_t *out, int cap, wchar_t exe[MAX_PATH]) {
    out[0] = 0;
    exe[0] = 0;
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    wchar_t cls[64] = L"";
    GetClassNameW(w, cls, 64);
    if (!wcscmp(cls, L"ApplicationFrameWindow")) {
        DWORD pids[2] = { pid, 0 };
        EnumChildWindows(w, find_guest, (LPARAM)pids);
        if (pids[1]) pid = pids[1];
    }
    HANDLE p = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : NULL;
    if (p) {
        wchar_t path[MAX_PATH * 2];
        DWORD n = MAX_PATH * 2;
        if (QueryFullProcessImageNameW(p, 0, path, &n)) {
            const wchar_t *name = wcsrchr(path, L'\\');
            lstrcpynW(exe, name ? name + 1 : path, MAX_PATH);
            app_from_path(path, out, cap);
        }
        CloseHandle(p);
    }
    if (!out[0]) lstrcpynW(out, L"Unknown", cap);
}

static int window_bounds(HWND w, RECT *r) {
    if (SUCCEEDED(DwmGetWindowAttribute(w, DWMWA_EXTENDED_FRAME_BOUNDS, r, sizeof(*r)))) return 1;
    return GetWindowRect(w, r) != 0;
}

// An ordinary application window that is on screen now.
static int window_listable(HWND w) {
    if (!IsWindow(w) || !IsWindowVisible(w) || IsIconic(w)) return 0;
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if (pid == GetCurrentProcessId()) return 0;
    LONG_PTR ex = GetWindowLongPtrW(w, GWL_EXSTYLE);
    if (ex & (WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE)) return 0;
    DWORD cloaked = 0;                 // other virtual desktops, suspended store apps
    if (SUCCEEDED(DwmGetWindowAttribute(w, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) return 0;
    wchar_t cls[64] = L"";
    GetClassNameW(w, cls, 64);
    if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") || !wcscmp(cls, L"RedeyeTray")) return 0;
    RECT r;
    if (!window_bounds(w, &r)) return 0;
    return r.right - r.left >= 40 && r.bottom - r.top >= 40;
}

static void tabless(wchar_t *s) {
    for (; *s; s++) if (*s == L'\t' || *s == L'\n' || *s == L'\r') *s = L' ';
}

typedef struct { wchar_t *text; size_t cap, len; } WindowText;

static BOOL CALLBACK list_window(HWND w, LPARAM user) {
    WindowText *t = (WindowText *)user;
    if (!window_listable(w)) return TRUE;
    wchar_t app[128], exe[MAX_PATH], title[201] = L"", line[480];
    window_app(w, app, 128, exe);
    // Under the name on the never list, so that the core knows it for one of those.
    const wchar_t *never = never_name(app, exe);
    if (never) lstrcpynW(app, never, 128);
    GetWindowTextW(w, title, 201);
    size_t tn = wcslen(title);
    if (tn && IS_HIGH_SURROGATE(title[tn - 1])) title[tn - 1] = 0;      // cut in the middle of a character
    tabless(app); tabless(title);
    RECT r;
    window_bounds(w, &r);
    int n = _snwprintf(line, 480, L"%u\t%ls\t%ls\t%ld\t%ld\t%ld\t%ld\n", (unsigned)(UINT_PTR)w, app, title,
                       (long)r.left, (long)r.top, (long)(r.right - r.left), (long)(r.bottom - r.top));
    if (n <= 0 || n >= 480) return TRUE;
    if (t->len + (size_t)n + 1 > t->cap) return FALSE;
    memcpy(t->text + t->len, line, (size_t)n * sizeof(wchar_t));
    t->len += (size_t)n;
    t->text[t->len] = 0;
    return TRUE;
}

// Ordinary windows on screen, front to back, one per line:
// id \t app \t title \t x \t y \t w \t h. Returns the length; when they do not all fit,
// the ones in front that do.
int64_t redeye_window_list(uint8_t *out, size_t cap, int32_t titles) {
    (void)titles;   // the core leaves them out when they are not for the agent
    rd_init();
    WindowText t = { (wchar_t *)calloc(65536, sizeof(wchar_t)), 65536, 0 };
    if (!t.text) return -1;
    EnumWindows(list_window, (LPARAM)&t);
    int64_t n = 0;
    for (wchar_t *line = t.text; *line && (size_t)n < cap; ) {
        wchar_t *end = wcschr(line, L'\n') + 1;
        int got = WideCharToMultiByte(CP_UTF8, 0, line, (int)(end - line), (char *)out + n, (int)(cap - (size_t)n), NULL, NULL);
        if (got <= 0) break;
        n += got;
        line = end;
    }
    free(t.text);
    return n;
}

typedef struct { RECT *r; int n, cap, lost; } Hidden;

// A preview of an earlier shot, or its tooltip, that Windows did not agree to leave out of captures.
static int preview_in_captures(HWND w) {
    wchar_t cls[32];
    DWORD how = 0;
    if (!GetClassNameW(w, cls, 32) || (lstrcmpW(cls, L"RedeyeThumb") && lstrcmpW(cls, L"RedeyeTip"))) return 0;
    return !GetWindowDisplayAffinity(w, &how) || how != 0x11 /* WDA_EXCLUDEFROMCAPTURE */;
}

static BOOL CALLBACK hidden_window(HWND w, LPARAM user) {
    Hidden *b = (Hidden *)user;
    if (!IsWindowVisible(w) || IsIconic(w)) return TRUE;
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(w, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) return TRUE;
    if (!preview_in_captures(w)) {
        if (!g_never_n) return TRUE;
        wchar_t app[128], exe[MAX_PATH];
        window_app(w, app, 128, exe);
        if (!never_name(app, exe)) return TRUE;
    }
    RECT r;
    if (!window_bounds(w, &r)) return TRUE;
    if (b->n == b->cap) {
        RECT *more = (RECT *)realloc(b->r, (size_t)(b->cap + 32) * sizeof(RECT));
        if (!more) { b->lost = 1; return FALSE; }
        b->r = more; b->cap += 32;
    }
    b->r[b->n++] = r;
    return TRUE;
}

// Adds where the windows are that no capture may show: every window of an app on the never list, and every
// preview that would be in the picture. Their whole rectangles, even where another window covers them.
static void hidden_now(Hidden *b) { EnumWindows(hidden_window, (LPARAM)b); }

// Copies the screen with `copy` and blacks those windows out of the picture. They can move or close while it
// is copied, so where they were before and where they are after both go black, and when that is not the same
// the copy is made again. 1 ok, 0 failed: then the buffer holds nothing.
int rd_grab_guarded(int (*copy)(void *), void *user, uint8_t *rgba, int64_t x, int64_t y, int64_t w, int64_t h) {
    int ok = 0;
    for (int go = 0; go < 6 && !ok && !g_never_lost; go++) {
        Hidden b = {0};
        hidden_now(&b);
        // A window that closes or moves shows a little longer than it is there.
        if (g_never_n) { Sleep(go ? 50 : 250); DwmFlush(); }
        int first = b.n;
        if (g_never_n) hidden_now(&b);
        int mid = b.n;
        if (!copy(user)) { free(b.r); break; }
        hidden_now(&b);
        ok = !b.lost && (!g_never_n || (b.n - mid == mid - first && !memcmp(b.r + first, b.r + mid, (size_t)(mid - first) * sizeof(RECT))));
        for (int i = 0; ok && i < b.n; i++) {
            int64_t x0 = b.r[i].left - x, y0 = b.r[i].top - y, x1 = b.r[i].right - x, y1 = b.r[i].bottom - y;
            if (x0 < 0) x0 = 0;
            if (y0 < 0) y0 = 0;
            if (x1 > w) x1 = w;
            if (y1 > h) y1 = h;
            for (int64_t row = y0; row < y1; row++) {
                uint8_t *px = rgba + ((size_t)row * (size_t)w + (size_t)x0) * 4;
                for (int64_t col = x0; col < x1; col++, px += 4) { px[0] = 0; px[1] = 0; px[2] = 0; px[3] = 255; }
            }
        }
        free(b.r);
    }
    if (!ok) memset(rgba, 0, (size_t)w * (size_t)h * 4);
    return ok;
}

// PrintWindow waits for the window to draw itself, for ever when its program is stuck. So a thread of its own
// does it, and is left behind when it takes too long (the command ends soon after).
typedef struct { HWND w; int ww, wh; uint8_t *px; int ok; volatile LONG users; } Draw;

static void draw_leave(Draw *d) {
    if (InterlockedDecrement(&d->users)) return;
    free(d->px); free(d);
}

static DWORD WINAPI draw_thread(void *user) {
    Draw *d = (Draw *)user;
    BITMAPINFO bi = {0};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = d->ww; bi.bmiHeader.biHeight = -d->wh;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    HDC mem = CreateCompatibleDC(NULL);
    HBITMAP bmp = CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (mem && bmp && bits) {
        HGDIOBJ old = SelectObject(mem, bmp);
        if (PrintWindow(d->w, mem, 2 /* PW_RENDERFULLCONTENT */)) {
            GdiFlush();
            memcpy(d->px, bits, (size_t)d->ww * (size_t)d->wh * 4);
            d->ok = 1;
        }
        SelectObject(mem, old);
    }
    if (bmp) DeleteObject(bmp);
    if (mem) DeleteDC(mem);
    draw_leave(d);
    return 0;
}

// One window by its id, on its own: nothing in front of it is in the picture.
// 0 ok, 3 capture failed, 4 buffer too small, 5 no such window (or one that is never shared), 9 it does
// not draw itself: its place on the screen is no answer, since what is in front of it would be in the picture.
int32_t redeye_grab_window(uint8_t *buf, size_t len, uint32_t id, uint32_t *out_w, uint32_t *out_h) {
    rd_init();
    HWND w = (HWND)(UINT_PTR)id;
    if (!window_listable(w)) return 5;
    wchar_t app[128], exe[MAX_PATH];
    window_app(w, app, 128, exe);
    if (g_never_lost || never_name(app, exe)) return 5;
    RECT wr, fr;
    if (!GetWindowRect(w, &wr) || !window_bounds(w, &fr)) return 3;
    int ww = wr.right - wr.left, wh = wr.bottom - wr.top;
    // The window rectangle includes invisible resize borders; the frame bounds are what shows.
    int cx = fr.left - wr.left, cy = fr.top - wr.top, cw = fr.right - fr.left, ch = fr.bottom - fr.top;
    if (cx < 0) cx = 0;
    if (cy < 0) cy = 0;
    if (cx + cw > ww) cw = ww - cx;
    if (cy + ch > wh) ch = wh - cy;
    if (cw <= 0 || ch <= 0) return 3;
    if ((size_t)cw * (size_t)ch * 4 > len) return 4;

    Draw *d = (Draw *)calloc(1, sizeof(Draw));
    if (!d) return 3;
    d->w = w; d->ww = ww; d->wh = wh; d->users = 2;
    d->px = (uint8_t *)malloc((size_t)ww * (size_t)wh * 4);
    HANDLE t = d->px ? CreateThread(NULL, 0, draw_thread, d, 0, NULL) : NULL;
    if (!t) { free(d->px); free(d); return 3; }
    int lit = 0;
    if (WaitForSingleObject(t, 5000) == WAIT_OBJECT_0 && d->ok) {
        for (int y = 0; y < ch; y++) {
            const uint8_t *row = d->px + ((size_t)(y + cy) * (size_t)ww + (size_t)cx) * 4;
            uint8_t *dst = buf + (size_t)y * (size_t)cw * 4;
            for (int x = 0; x < cw; x++, row += 4, dst += 4) {
                dst[0] = row[2]; dst[1] = row[1]; dst[2] = row[0]; dst[3] = 255;
                lit |= row[0] | row[1] | row[2];
            }
        }
    }
    CloseHandle(t);
    draw_leave(d);
    if (!lit) return 9;                // an all-black picture means the window did not draw itself
    *out_w = (uint32_t)cw; *out_h = (uint32_t)ch;
    return 0;
}

// ---------------------------------------------------------------------------------------------
// One Redeye doing the capture
// ---------------------------------------------------------------------------------------------

// `redeye area`, `redeye capture` or `redeye scroll` with nothing else, while the tray app runs: the app does it
// (its settings, its preview). A shot picked from the history or joined by scrolling is shown there
// too, and is not waited for. 1 done, 0 when this process should do it, 2 when it should and then show the
// shot there, 3 canceled, 4 failed or the app is gone, 5 another capture is open.
int32_t redeye_handoff(uint32_t action) {
    if (g_msg) return 0;                                   // we are the app
    HWND other = FindWindowW(L"RedeyeTray", NULL);
    if (!other) return 0;
    // The app takes no whole screen because a message says so (any program can send one): 2 has the command
    // take it, with the person's settings, and then ask for the preview.
    if (action == ACT_SCREEN) return 2;
    UINT act = action == ACT_AREA || action == ACT_SHOW || action == ACT_SCROLL ? action : 0;
    if (!act) return 0;
    if (act == ACT_SHOW) return PostMessageW(other, WM_APP + 2, act, 0) ? 1 : 0;
    DWORD pid = 0;
    GetWindowThreadProcessId(other, &pid);
    Hand h = { act, GetCurrentProcessId(), { 0 } };
    HANDLE wait[4] = { 0 };                                // how it ended, then the app itself
    int made = 0;
    for (; made < 3; made++) {
        wait[made] = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (!wait[made]) break;
        h.ended[made] = (uint64_t)(ULONG_PTR)wait[made];
    }
    wait[3] = OpenProcess(SYNCHRONIZE, FALSE, pid);
    COPYDATASTRUCT c = { HAND_MARK, sizeof(h), &h };
    DWORD_PTR said = 0;
    int32_t rc = -1;
    if (made < 3) rc = 4;
    else if (!SendMessageTimeoutW(other, WM_COPYDATA, 0, (LPARAM)&c, SMTO_ABORTIFHUNG, 10000, &said)) rc = IsWindow(other) ? 4 : 0;
    else if (said == HAND_BUSY) rc = 5;
    else if (said == HAND_TAKEN_UNHEARD) rc = 1;
    else if (said != HAND_TAKEN) rc = PostMessageW(other, WM_APP + 2, act, 0) ? 1 : 0;      // it does not say how it ends
    while (rc < 0) {
        DWORD got = WaitForMultipleObjects(wait[3] ? 4 : 3, wait, FALSE, 500);
        if (got == WAIT_OBJECT_0) rc = 1;
        else if (got == WAIT_OBJECT_0 + 2) rc = 3;
        else if (got != WAIT_TIMEOUT) rc = 4;              // failed, or the app is gone
        else if (!IsWindow(other) || IsHungAppWindow(other)) rc = WaitForSingleObject(wait[0], 0) == WAIT_OBJECT_0 ? 1 : 4;
    }
    for (int i = 0; i < 4; i++) if (wait[i]) CloseHandle(wait[i]);
    return rc;
}

// 1 when the tray app runs in another process.
int32_t redeye_app_running(void) { return !g_msg && FindWindowW(L"RedeyeTray", NULL) ? 1 : 0; }
