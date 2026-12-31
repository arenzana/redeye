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
// The corner window: the preview after a capture, and the confirm step of an agent request
// ---------------------------------------------------------------------------------------------

enum { TB_SAVE = 1, TB_REVEAL, TB_MARKUP, TB_CLOSE, TB_SHARE, TB_CANCEL };
typedef struct { int id, main; RECT r; const wchar_t *label; } ThumbButton;

static struct {
    HWND wnd, card;
    double s;
    int w, h;
    int confirm;                   // the two-button form
    int answer;                    // confirm: -1 waiting, 1 share, 0 cancel
    HBITMAP img;
    int iw, ih;
    ThumbButton b[3];
    int nb, pressed, hover;
    int img_down;                  // a press on the picture, which may become a drag
    POINT down_at;
    wchar_t file[MAX_PATH * 2];    // the shot as a temporary PNG, for dragging out
} g_th;

static uint8_t *g_thumb_png;
static size_t g_thumb_len;

// The shot in the preview, for the mark-up editor. Writes it when it fits; returns its length.
int64_t redeye_thumb_png(uint8_t *out, size_t cap) {
    if (!g_thumb_png) return 0;
    if (g_thumb_len <= cap) memcpy(out, g_thumb_png, g_thumb_len);
    return (int64_t)g_thumb_len;
}

static int tpx(double v) { return (int)(v * g_th.s + 0.5); }

static RECT thumb_well(void) {
    RECT r = { tpx(12), tpx(12), g_th.w - tpx(12), g_th.h - tpx(12) - tpx(44) };
    return r;
}

static void thumb_paint(HDC dc, int w, int h, void *user) {
    (void)user;
    card_fonts(g_th.s);
    fill(dc, 0, 0, w, h, C_BG);
    // A hairline, for the snapshot and for Windows 10, where the system draws no rounded border.
    HPEN pen = CreatePen(PS_SOLID, 1, C_LINE);
    HGDIOBJ op = SelectObject(dc, pen), ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Rectangle(dc, 0, 0, w, h);
    SelectObject(dc, op); SelectObject(dc, ob);
    DeleteObject(pen);

    RECT well = thumb_well();
    fill(dc, well.left, well.top, well.right - well.left, well.bottom - well.top, C_INK);
    if (g_th.img) {
        int ww = well.right - well.left, wh = well.bottom - well.top;
        double k = (double)ww / g_th.iw;
        if ((double)wh / g_th.ih < k) k = (double)wh / g_th.ih;
        if (k > 1.0) k = 1.0;
        int dw = (int)(g_th.iw * k + 0.5), dh = (int)(g_th.ih * k + 0.5);
        if (dw < 1) dw = 1;
        if (dh < 1) dh = 1;
        HDC src = CreateCompatibleDC(dc);
        HGDIOBJ old = SelectObject(src, g_th.img);
        SetStretchBltMode(dc, HALFTONE);
        SetBrushOrgEx(dc, 0, 0, NULL);
        StretchBlt(dc, well.left + (ww - dw) / 2, well.top + (wh - dh) / 2, dw, dh, src, 0, 0, g_th.iw, g_th.ih, SRCCOPY);
        SelectObject(src, old);
        DeleteDC(src);
    }
    for (int i = 0; i < g_th.nb; i++) {
        ThumbButton *b = &g_th.b[i];
        int down = g_th.pressed == i + 1 && g_th.hover == i + 1;
        COLORREF face = b->main ? (down ? RGB(0xA9, 0x2B, 0x30) : C_REDFILL) : (down ? RGB(0x2A, 0x2D, 0x33) : RGB(0x1E, 0x20, 0x24));
        HBRUSH br = CreateSolidBrush(face);
        HPEN bp = CreatePen(PS_SOLID, 1, b->main ? face : C_LINE);
        HGDIOBJ o1 = SelectObject(dc, br), o2 = SelectObject(dc, bp);
        RoundRect(dc, b->r.left, b->r.top, b->r.right, b->r.bottom, tpx(10), tpx(10));
        SelectObject(dc, o1); SelectObject(dc, o2);
        DeleteObject(br); DeleteObject(bp);
        HGDIOBJ of = SelectObject(dc, g_cf.btn);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        RECT r = b->r;
        DrawTextW(dc, b->label, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(dc, of);
    }
}

static int thumb_hit(int x, int y) {
    POINT p = { x, y };
    for (int i = 0; i < g_th.nb; i++) if (PtInRect(&g_th.b[i].r, p)) return i + 1;
    return 0;
}

void redeye_thumb_close(void);

static void thumb_act(int id) {
    switch (id) {
    case TB_SAVE: redeye_post_action(ACT_THUMB_SAVE, 0); break;      // the core saves, then closes it
    case TB_REVEAL: redeye_post_action(ACT_OPEN, 0); redeye_thumb_close(); break;
    case TB_MARKUP:
        redeye_post_action(ACT_MARKUP, 0);               // the core opens the editor and closes this
        break;
    case TB_CLOSE: redeye_thumb_close(); break;
    case TB_SHARE: g_th.answer = 1; break;
    case TB_CANCEL: g_th.answer = 0; break;
    }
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

// Writes the shot as a file to drag. Only then: most shots are never dragged.
static int thumb_file(void) {
    if (g_th.file[0]) return 1;
    wchar_t dir[MAX_PATH + 16];
    if (!g_thumb_png || !thumb_dir(dir)) return 0;
    CreateDirectoryW(dir, NULL);
    SYSTEMTIME t;
    GetLocalTime(&t);
    _snwprintf(g_th.file, MAX_PATH * 2, L"%lsShot %04u-%02u-%02u at %02u.%02u.%02u.png", dir,
               t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    HANDLE f = CreateFileW(g_th.file, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD wrote = 0;
    int ok = f != INVALID_HANDLE_VALUE && WriteFile(f, g_thumb_png, (DWORD)g_thumb_len, &wrote, NULL) && wrote == g_thumb_len;
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    if (!ok) g_th.file[0] = 0;
    return ok;
}

// Drags the shot out as a file. Returns 1 when something took it.
static int thumb_drag(HWND w) {
    if (!thumb_file()) return 0;
    OleInitialize(NULL);
    IShellItem *item = NULL;
    if (FAILED(SHCreateItemFromParsingName(g_th.file, NULL, &IID_IShellItem, (void **)&item)) || !item) return 0;
    IDataObject *data = NULL;
    int taken = 0;
    if (SUCCEEDED(IShellItem_BindToHandler(item, NULL, &BHID_DataObject, &IID_IDataObject, (void **)&data)) && data) {
        DWORD effect = DROPEFFECT_NONE;
        HRESULT hr = SHDoDragDrop(w, data, NULL, DROPEFFECT_COPY, &effect);
        taken = hr == DRAGDROP_S_DROP && effect != DROPEFFECT_NONE;
        IDataObject_Release(data);
    }
    IShellItem_Release(item);
    return taken;
}

static LRESULT CALLBACK thumb_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;          // a click here never takes the keyboard
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, g_th.w, g_th.h);
        HGDIOBJ old = SelectObject(mem, bmp);
        thumb_paint(mem, g_th.w, g_th.h, NULL);
        BitBlt(dc, 0, 0, g_th.w, g_th.h, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp); DeleteDC(mem);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        g_th.pressed = g_th.hover = thumb_hit(x, y);
        RECT well = thumb_well();
        POINT p = { x, y };
        g_th.img_down = !g_th.pressed && !g_th.confirm && PtInRect(&well, p);
        g_th.down_at = p;
        SetCapture(w);
        InvalidateRect(w, NULL, FALSE);
        return 0;
    }
    case WM_MOUSEMOVE: {
        int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        if (g_th.img_down && (abs(x - g_th.down_at.x) > 4 || abs(y - g_th.down_at.y) > 4)) {
            g_th.img_down = 0;
            ReleaseCapture();
            if (thumb_drag(w)) redeye_thumb_close();      // dropped somewhere: its job is done
            return 0;
        }
        int hit = thumb_hit(x, y);
        if (hit != g_th.hover) { g_th.hover = hit; InvalidateRect(w, NULL, FALSE); }
        return 0;
    }
    case WM_LBUTTONUP: {
        int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        int pressed = g_th.pressed;
        g_th.pressed = 0; g_th.img_down = 0;
        if (GetCapture() == w) ReleaseCapture();
        InvalidateRect(w, NULL, FALSE);
        if (pressed && thumb_hit(x, y) == pressed) thumb_act(g_th.b[pressed - 1].id);
        return 0;
    }
    // For scripted tests: WM_APP + 3 with a button number (1 = the first) presses it.
    case WM_APP + 3:
        if (wp >= 1 && (int)wp <= g_th.nb) thumb_act(g_th.b[wp - 1].id);
        return 0;
    case WM_CLOSE:
        if (g_th.confirm) g_th.answer = 0; else redeye_thumb_close();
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
        card_layout(dc, 0, 0, g_th.s, 1);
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

static void thumb_add(int id, const wchar_t *label, int main, int *left, int *right, int from_right) {
    HDC dc = GetDC(NULL);
    HGDIOBJ old = SelectObject(dc, g_cf.btn);
    SIZE sz = {0};
    GetTextExtentPoint32W(dc, label, (int)wcslen(label), &sz);
    SelectObject(dc, old);
    ReleaseDC(NULL, dc);
    int w = sz.cx + tpx(24), y = g_th.h - tpx(12) - tpx(28);
    ThumbButton *b = &g_th.b[g_th.nb++];
    b->id = id; b->main = main; b->label = label;
    if (from_right) { b->r.right = *right; b->r.left = *right - w; *right = b->r.left - tpx(8); }
    else { b->r.left = *left; b->r.right = *left + w; *left = b->r.right + tpx(8); }
    b->r.top = y; b->r.bottom = y + tpx(28);
}

// Keeps the picture only at the size it is shown: the preview can stay for hours, and a whole
// screen takes tens of megabytes.
static void thumb_shrink(void) {
    RECT well = thumb_well();
    double k = (double)(well.right - well.left) / g_th.iw, kh = (double)(well.bottom - well.top) / g_th.ih;
    if (kh < k) k = kh;
    if (k >= 1.0) return;
    int w = (int)(g_th.iw * k + 0.5), h = (int)(g_th.ih * k + 0.5);
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    HDC dc = GetDC(NULL), from = CreateCompatibleDC(dc), to = CreateCompatibleDC(dc);
    BITMAPINFO bi = { { sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB, 0, 0, 0, 0, 0 }, { { 0 } } };
    void *bits = NULL;
    HBITMAP tiny = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (tiny) {
        HGDIOBJ of = SelectObject(from, g_th.img), ot = SelectObject(to, tiny);
        SetStretchBltMode(to, HALFTONE);
        SetBrushOrgEx(to, 0, 0, NULL);
        StretchBlt(to, 0, 0, w, h, from, 0, 0, g_th.iw, g_th.ih, SRCCOPY);
        SelectObject(from, of); SelectObject(to, ot);
        DeleteObject(g_th.img);
        g_th.img = tiny; g_th.iw = w; g_th.ih = h;
    }
    DeleteDC(from); DeleteDC(to);
    ReleaseDC(NULL, dc);
}

// Builds the corner window for `png`. `confirm`: the two-button form. Returns 0 when it is ready
// (not yet shown).
static int thumb_build(const uint8_t *png, size_t len, int confirm, int saved) {
    rd_init();
    redeye_thumb_close();
    if (!len) return 1;
    g_thumb_png = (uint8_t *)malloc(len);
    if (!g_thumb_png) return 1;
    memcpy(g_thumb_png, png, len);
    g_thumb_len = len;

    memset(&g_th, 0, sizeof(g_th));
    g_th.confirm = confirm;
    g_th.answer = -1;
    g_th.img = ag_load_png(png, len, &g_th.iw, &g_th.ih);
    if (!g_th.img) return 1;

    POINT cur = {0, 0};
    GetCursorPos(&cur);
    g_th.s = ag_scale_at(cur);
    if (GetEnvironmentVariableW(L"REDEYE_THUMB_SNAPSHOT", NULL, 0)) g_th.s = 2.0;   // a sharp picture for the docs
    card_fonts(g_th.s);
    g_th.w = tpx(272); g_th.h = tpx(216);

    if (!confirm) thumb_sweep();             // the last shot's temporary file has done its job

    // As wide as its buttons need in this language, never under 272.
    {
        const wchar_t *labels[3] = { NULL, NULL, NULL };
        int nl = 0;
        if (confirm) { labels[nl++] = T("Share with Agent"); labels[nl++] = T("Cancel"); }
        else { labels[nl++] = saved ? T("Show in Folder") : T("Save"); labels[nl++] = T("Mark Up"); labels[nl++] = T("Close"); }
        HDC dc = GetDC(NULL);
        int need = tpx(24) + (nl - 1) * tpx(8) + tpx(12);       // margins, gaps, and air before the right-hand button
        for (int i = 0; i < nl; i++) need += card_width_of(dc, g_cf.btn, labels[i]) + tpx(24);
        ReleaseDC(NULL, dc);
        if (need > g_th.w) g_th.w = need;
    }
    thumb_shrink();
    int left = tpx(12), right = g_th.w - tpx(12);
    if (confirm) {
        thumb_add(TB_SHARE, T("Share with Agent"), 1, &left, &right, 0);
        thumb_add(TB_CANCEL, T("Cancel"), 0, &left, &right, 1);
    } else {
        if (saved) thumb_add(TB_REVEAL, T("Show in Folder"), 1, &left, &right, 0);
        else thumb_add(TB_SAVE, T("Save"), 1, &left, &right, 0);
        thumb_add(TB_MARKUP, T("Mark Up"), 0, &left, &right, 0);
        thumb_add(TB_CLOSE, T("Close"), 0, &left, &right, 1);
    }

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
    // Bottom-left of the monitor the pointer is on, above the taskbar.
    MONITORINFO mi = { sizeof(mi) };
    GetMonitorInfoW(MonitorFromPoint(cur, MONITOR_DEFAULTTOPRIMARY), &mi);
    int x = mi.rcWork.left + tpx(20), y = mi.rcWork.bottom - tpx(20) - g_th.h;
    g_th.wnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"RedeyeThumb", L"Redeye Preview",
                               WS_POPUP, x, y, g_th.w, g_th.h, NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (!g_th.wnd) return 1;
    round_corners(g_th.wnd);

    // No picker came first (a window was asked for by name): the request card goes above, so
    // who is asking and why is on screen with the two choices.
    if (confirm && g_rq.active && !g_rq.seen) {
        g_rq.footer = T("Nothing is shared until you choose below.");
        HDC dc = GetDC(NULL);
        int ch = card_layout(dc, 0, 0, g_th.s, 0);
        ReleaseDC(NULL, dc);
        g_th.card = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT, L"RedeyeCard",
                                    L"Redeye Request", WS_POPUP, x, y - tpx(10) - ch, card_width(g_th.s), ch,
                                    NULL, NULL, GetModuleHandleW(NULL), NULL);
        if (g_th.card) round_corners(g_th.card);
    }
    return 0;
}

static void snap_cardwin(HDC dc, int w, int h, void *user) {
    (void)user;
    fill(dc, 0, 0, w, h, C_BG);
    card_layout(dc, 0, 0, g_th.s, 1);
}

// REDEYE_THUMB_SNAPSHOT names a file: write what the corner window shows to it (and the card
// above it, when there is one, to the same name plus ".card.png").
static void thumb_snapshot(void) {
    wchar_t path[MAX_PATH * 2];
    if (!ag_env("REDEYE_THUMB_SNAPSHOT", path, MAX_PATH * 2 - 16)) return;
    ag_render_png(g_th.w, g_th.h, path, thumb_paint, NULL);
    if (g_th.card) {
        RECT c; GetClientRect(g_th.card, &c);
        wcscat(path, L".card.png");
        ag_render_png(c.right, c.bottom, path, snap_cardwin, NULL);
    }
}

// Shows the preview for a new shot (replacing any earlier one). `saved` says a file was already
// written, so the first button offers the folder instead of saving again. It stays until it is
// closed, used, dragged out, or replaced by the next shot.
void redeye_thumb_show(const uint8_t *png, size_t len, int32_t saved) {
    if (thumb_build(png, len, 0, saved) != 0) return;
    thumb_snapshot();
    wchar_t v[4];
    if (GetEnvironmentVariableW(L"REDEYE_ONBOARD_HIDDEN", v, 4) != 0) return;
    rd_show_quietly(g_th.wnd);
}

// Writes the previewed shot to `path`. 0 on success.
int32_t redeye_thumb_save(const uint8_t *path, size_t len) {
    if (!g_thumb_png) return 1;
    wchar_t *w = rd_wide(path, len);
    if (!w) return 1;
    for (wchar_t *c = w; *c; c++) if (*c == L'/') *c = L'\\';
    HANDLE f = CreateFileW(w, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    if (f == INVALID_HANDLE_VALUE) return 1;
    DWORD wrote = 0;
    BOOL ok = WriteFile(f, g_thumb_png, (DWORD)g_thumb_len, &wrote, NULL) && wrote == g_thumb_len;
    CloseHandle(f);
    return ok ? 0 : 1;
}

void redeye_thumb_close(void) {
    if (g_th.card) { DestroyWindow(g_th.card); g_th.card = NULL; }
    if (g_th.wnd) { DestroyWindow(g_th.wnd); g_th.wnd = NULL; }
    if (g_th.img) { DeleteObject(g_th.img); g_th.img = NULL; }
    free(g_thumb_png);
    g_thumb_png = NULL; g_thumb_len = 0;
    g_th.nb = 0;
    // The temporary file stays until the next shot or quitting: a drop target may still be reading it.
}

// The last step of an agent request: the picked shot in the corner with two choices and nothing
// else. Blocks until the person chooses. 1 = share with the agent, 0 = cancel.
int32_t redeye_thumb_confirm(const uint8_t *png, size_t len) {
    if (thumb_build(png, len, 1, 0) != 0) return 0;
    thumb_snapshot();
    wchar_t v[4];
    if (GetEnvironmentVariableW(L"REDEYE_ONBOARD_HIDDEN", v, 4) != 0) { redeye_thumb_close(); return 0; }
    if (g_th.card) rd_show_quietly(g_th.card);
    rd_show_quietly(g_th.wnd);
    while (g_th.answer < 0) {
        MSG m;
        BOOL got = GetMessageW(&m, NULL, 0, 0);
        if (got <= 0) { g_th.answer = 0; break; }
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    int answer = g_th.answer;
    redeye_thumb_close();
    rd_pump(30);
    return answer;
}

// ---------------------------------------------------------------------------------------------
// Windows on screen, for the agent commands
// ---------------------------------------------------------------------------------------------

static wchar_t g_never[32][96];    // app names never to capture
static int g_never_n;

// Names of apps to leave out of every later capture, one per line. Empty clears the list.
extern int redeye_agent_run;
void redeye_grab_exclude(const uint8_t *names, size_t n) {
    redeye_agent_run = 1;   // only agent requests set a never list
    g_never_n = 0;
    wchar_t *all = n ? rd_wide(names, n) : NULL;
    if (!all) return;
    wchar_t *line = all;
    while (line && *line && g_never_n < 32) {
        wchar_t *end = wcschr(line, L'\n');
        if (end) *end = 0;
        while (*line == L' ') line++;
        size_t len = wcslen(line);
        while (len && (line[len - 1] == L' ' || line[len - 1] == L'\r')) line[--len] = 0;
        if (len) lstrcpynW(g_never[g_never_n++], line, 96);
        line = end ? end + 1 : NULL;
    }
    free(all);
}

// The entry of the never list that names this app, or NULL: by the name people see, which can be
// translated, or by its program file ("Signal", "signal.exe"). Capitals do not matter.
static const wchar_t *never_name(const wchar_t *app, const wchar_t *exe) {
    size_t n = wcslen(exe);
    if (n > 4 && !_wcsicmp(exe + n - 4, L".exe")) n -= 4;
    for (int i = 0; i < g_never_n; i++) {
        if (!_wcsicmp(g_never[i], app)) return g_never[i];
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
int64_t redeye_window_list(uint8_t *out, size_t cap) {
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

typedef struct { uint8_t *rgba; int64_t x, y, w, h; } Blackout;

static BOOL CALLBACK black_window(HWND w, LPARAM user) {
    Blackout *b = (Blackout *)user;
    if (!IsWindowVisible(w) || IsIconic(w)) return TRUE;
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(w, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) return TRUE;
    wchar_t app[128], exe[MAX_PATH];
    window_app(w, app, 128, exe);
    if (!never_name(app, exe)) return TRUE;
    RECT r;
    if (!window_bounds(w, &r)) return TRUE;
    int64_t x0 = r.left - b->x, y0 = r.top - b->y, x1 = r.right - b->x, y1 = r.bottom - b->y;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > b->w) x1 = b->w;
    if (y1 > b->h) y1 = b->h;
    for (int64_t y = y0; y < y1; y++) {
        uint8_t *row = b->rgba + ((size_t)y * (size_t)b->w + (size_t)x0) * 4;
        for (int64_t x = x0; x < x1; x++, row += 4) { row[0] = 0; row[1] = 0; row[2] = 0; row[3] = 255; }
    }
    return TRUE;
}

// Blacks out, in a capture of the screen rectangle (x, y, w, h), every window of an app on the
// never list: its whole rectangle, even where another window covers it.
void rd_blackout(uint8_t *rgba, int64_t x, int64_t y, int64_t w, int64_t h) {
    if (!g_never_n) return;
    Blackout b = { rgba, x, y, w, h };
    EnumWindows(black_window, (LPARAM)&b);
}

int32_t redeye_grab(uint8_t *buf, size_t len, int64_t x, int64_t y, int64_t w, int64_t h,
                    uint32_t *out_w, uint32_t *out_h);

// One window by its id, on its own: nothing in front of it is in the picture.
// 0 ok, 3 capture failed, 4 buffer too small, 5 no such window (or one that is never shared).
int32_t redeye_grab_window(uint8_t *buf, size_t len, uint32_t id, uint32_t *out_w, uint32_t *out_h) {
    rd_init();
    HWND w = (HWND)(UINT_PTR)id;
    if (!window_listable(w)) return 5;
    wchar_t app[128], exe[MAX_PATH];
    window_app(w, app, 128, exe);
    if (never_name(app, exe)) return 5;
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

    int ok = 0;
    BITMAPINFO bi = {0};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = ww; bi.bmiHeader.biHeight = -wh;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    HDC screen = GetDC(NULL);
    HDC mem = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (mem && bmp && bits) {
        HGDIOBJ old = SelectObject(mem, bmp);
        // PrintWindow waits for the window to draw itself, for ever when its program is stuck.
        DWORD_PTR answer = 0;
        int alive = SendMessageTimeoutW(w, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, 1500, &answer) != 0;
        if (alive && PrintWindow(w, mem, 2 /* PW_RENDERFULLCONTENT */)) {
            GdiFlush();
            const uint8_t *s = (const uint8_t *)bits;
            int lit = 0;
            for (int y = 0; y < ch; y++) {
                const uint8_t *row = s + ((size_t)(y + cy) * (size_t)ww + (size_t)cx) * 4;
                uint8_t *dst = buf + (size_t)y * (size_t)cw * 4;
                for (int x = 0; x < cw; x++, row += 4, dst += 4) {
                    dst[0] = row[2]; dst[1] = row[1]; dst[2] = row[0]; dst[3] = 255;
                    lit |= row[0] | row[1] | row[2];
                }
            }
            ok = lit != 0;             // an all-black picture means the window did not draw itself
        }
        SelectObject(mem, old);
    }
    if (bmp) DeleteObject(bmp);
    if (mem) DeleteDC(mem);
    ReleaseDC(NULL, screen);
    if (ok) { *out_w = (uint32_t)cw; *out_h = (uint32_t)ch; return 0; }
    // The window would not draw itself: take its place on the screen instead (what is in front
    // of it is then in the picture; never-listed apps are still blacked out).
    return redeye_grab(buf, len, fr.left, fr.top, cw, ch, out_w, out_h);
}

// ---------------------------------------------------------------------------------------------
// One Redeye doing the capture
// ---------------------------------------------------------------------------------------------

// `redeye area` or `redeye capture` with nothing else, while the tray app runs: the app does it
// (its settings, its preview). A shot picked from the history or joined by scrolling is shown there
// too. 1 when handed over, 0 when this process should do it.
int32_t redeye_handoff(uint32_t action) {
    if (g_msg) return 0;                                   // we are the app
    HWND other = FindWindowW(L"RedeyeTray", NULL);
    if (!other) return 0;
    UINT act = action == 1 ? ACT_AREA : action == 2 ? ACT_SCREEN : action == ACT_SHOW ? ACT_SHOW : 0;
    if (!act) return 0;
    return PostMessageW(other, WM_APP + 2, act, 0) ? 1 : 0;
}
