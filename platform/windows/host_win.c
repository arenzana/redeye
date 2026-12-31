// Redeye on Windows: displays, capture, clipboard, files, the capture overlay.
// The tray icon and the windows are in ui_win.c. The rules live in src/*.blood; this file only
// does what the core asks and reports raw input.
//
// The process is per-monitor DPI aware, so every coordinate here is a physical pixel and the
// scale reported to the core is 1.0.
#include "redeye_win.h"
#include "../common/canvas_script.h"
#include <wtsapi32.h>
#include <userenv.h>
#pragma comment(lib, "wtsapi32.lib")

#include <stdio.h>

typedef struct { uint32_t year, month, day, hour, minute, second; } RedeyeStamp;
typedef struct { uint32_t kind, key; double x, y; } RedeyeEvent;
enum { EV_NONE = 0, EV_DOWN = 1, EV_DRAG = 2, EV_UP = 3, EV_MOVE = 4, EV_KEY = 5 };
enum { KEY_ESCAPE = 1, KEY_SPACE = 2 };

// ---------------------------------------------------------------------------------------------
// The console
// ---------------------------------------------------------------------------------------------

#include <io.h>

// RedeyeApp.exe is the same program linked for the Windows subsystem, so that opening it from
// Explorer shows no console window. If it is started from a console anyway it should still
// print: output that was redirected is left alone, and otherwise the parent's console is
// attached. In redeye.exe (a console program) the handles are already there and this does
// nothing. It runs before the program's own code.
//
// A program without a console hands down nothing, or the number of a handle that is not ours.
// Printing would then fail, and a capture that worked would end as a failure: print to nowhere.
static int rd_can_print(DWORD which) {
    HANDLE h = GetStdHandle(which);
    if (!h || h == INVALID_HANDLE_VALUE) return 0;
    SetLastError(NO_ERROR);
    return GetFileType(h) != FILE_TYPE_UNKNOWN || GetLastError() == NO_ERROR;
}

static void rd_print_nowhere(DWORD which, FILE *f, int fd) {
    if (rd_can_print(which)) return;
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (nul == INVALID_HANDLE_VALUE) return;
    SetStdHandle(which, nul);
    if (freopen("NUL", "w", f)) _dup2(_fileno(f), fd);
}

// Takes a variable away, or gives it another value, for Windows and for the C runtime, which keeps its own
// copy. An environment can hold the same name twice, so it goes on until none is left.
static void set_variable(const wchar_t *name, const wchar_t *value) {
    char narrow[64];
    WideCharToMultiByte(CP_UTF8, 0, name, -1, narrow, sizeof(narrow), NULL, NULL);
    while (getenv(narrow) && _wputenv_s(name, L"") == 0) {}
    while (GetEnvironmentVariableW(name, NULL, 0) && SetEnvironmentVariableW(name, NULL)) {}
    if (value && *value) { _wputenv_s(name, value); SetEnvironmentVariableW(name, value); }
}

static int says_agent(const wchar_t *a, int first) {
    return (first && !wcscmp(a, L"agent")) || !wcscmp(a, L"--agent") || !wcscmp(a, L"--want") || !wcscmp(a, L"--reason") || !wcscmp(a, L"--session");
}

// An agent's request goes by the person's settings and by what the person does, not by what the agent put
// in the environment of the command: another home folder would bring other settings (no asking, no never
// list), and the variables for tests pick, answer or write out pictures. Runs before anything reads them.
__attribute__((constructor)) static void agent_environment(void) {
    // The two ways of splitting a command line differ in odd cases: either one counts.
    int n = 0, agent = 0;
    wchar_t **a = CommandLineToArgvW(GetCommandLineW(), &n), one[16];
    for (int i = 1; a && i < n; i++) agent |= says_agent(a[i], i == 1);
    LocalFree(a);
    for (int i = 1; i < __argc; i++)
        if (MultiByteToWideChar(CP_UTF8, 0, __argv[i], -1, one, 16)) agent |= says_agent(one, i == 1);
    if (!agent) return;

    // The home folder as the app gets it at sign-in: HOME when the person has set one, and the profile.
    wchar_t home[1024] = L"", profile[1024] = L"";
    HANDLE me = NULL;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE, &me)) {
        DWORD cap = 1024;
        if (!GetUserProfileDirectoryW(me, profile, &cap)) profile[0] = 0;
        wchar_t *env = NULL;
        if (CreateEnvironmentBlock((void **)&env, me, FALSE)) {
            for (wchar_t *e = env; *e; e += wcslen(e) + 1)
                if (!_wcsnicmp(e, L"HOME=", 5)) lstrcpynW(home, e + 5, 1024);
            DestroyEnvironmentBlock(env);
        }
        CloseHandle(me);
    }
    set_variable(L"HOME", home);
    set_variable(L"USERPROFILE", profile);
    static const wchar_t *const tests[] = { L"REDEYE_SELFTEST", L"REDEYE_THUMB_SNAPSHOT", L"REDEYE_SETTINGS_SNAPSHOT",
                                            L"REDEYE_CANVAS_SCRIPT", L"REDEYE_CANVAS_SNAPSHOT", L"REDEYE_LOG" };
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) set_variable(tests[i], NULL);
}

static void rd_attach(int have_out, int have_err);
__attribute__((constructor)) static void rd_console(void) {
    int have_out = rd_can_print(STD_OUTPUT_HANDLE), have_err = rd_can_print(STD_ERROR_HANDLE);
    if (have_out && have_err) return;
    if (AttachConsole(ATTACH_PARENT_PROCESS)) rd_attach(have_out, have_err);
    rd_print_nowhere(STD_OUTPUT_HANDLE, stdout, 1);
    rd_print_nowhere(STD_ERROR_HANDLE, stderr, 2);
}

static void rd_attach(int have_out, int have_err) {
    if (!have_out) {
        HANDLE con = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (con != INVALID_HANDLE_VALUE) {
            SetStdHandle(STD_OUTPUT_HANDLE, con);
            if (freopen("CONOUT$", "w", stdout)) { setvbuf(stdout, NULL, _IONBF, 0); _dup2(_fileno(stdout), 1); }
        }
    }
    if (!have_err) {
        HANDLE con = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (con != INVALID_HANDLE_VALUE) {
            SetStdHandle(STD_ERROR_HANDLE, con);
            if (freopen("CONOUT$", "w", stderr)) { setvbuf(stderr, NULL, _IONBF, 0); _dup2(_fileno(stderr), 2); }
        }
    }
}

// ---------------------------------------------------------------------------------------------
// Shared helpers
// ---------------------------------------------------------------------------------------------

void rd_init(void) {
    static int done;
    if (done) return;
    done = 1;
    // Must happen before the first window or metric query.
    if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE);
    }
}

// UTF-8 bytes to a newly allocated wide string (free with free()).
wchar_t *rd_wide(const uint8_t *p, size_t len) {
    int n = len ? MultiByteToWideChar(CP_UTF8, 0, (const char *)p, (int)len, NULL, 0) : 0;
    wchar_t *w = (wchar_t *)calloc((size_t)n + 1, sizeof(wchar_t));
    if (w && n) MultiByteToWideChar(CP_UTF8, 0, (const char *)p, (int)len, w, n);
    return w;
}

// The words for `english` in the current language (platform/common/strings.c), as UTF-16.
// Each answer is converted once and kept: callers pass string literals, and the language is
// chosen once, when the program starts.
const wchar_t *rd_tr(const char *english) {
    static struct { const char *text; wchar_t *wide; } kept[256];
    static int count;
    const char *t = redeye_tr(english);
    if (!t) t = english;
    for (int i = 0; i < count; i++) if (kept[i].text == t) return kept[i].wide;
    wchar_t *w = rd_wide((const uint8_t *)t, strlen(t));
    if (!w) return L"";
    if (count < 256) { kept[count].text = t; kept[count].wide = w; count++; }
    return w;
}

// Lets Windows deliver queued messages for `ms` milliseconds.
void rd_pump(DWORD ms) {
    DWORD end = GetTickCount() + ms;
    for (;;) {
        MSG m;
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
        DWORD now = GetTickCount();
        if ((int)(end - now) <= 0) break;
        MsgWaitForMultipleObjects(0, NULL, FALSE, end - now, QS_ALLINPUT);
    }
}

// Windows opened by a background (tray) program start behind others; this brings one forward.
void rd_bring_front(HWND w) {
    // Twice on purpose: a program started hidden (a scheduled task, some launchers) has its first
    // ShowWindow call overridden by the way it was started.
    ShowWindow(w, SW_SHOW);
    if (!IsWindowVisible(w)) ShowWindow(w, SW_SHOW);
    HWND fg = GetForegroundWindow();
    DWORD mine = GetCurrentThreadId();
    DWORD theirs = fg ? GetWindowThreadProcessId(fg, NULL) : 0;
    if (theirs && theirs != mine) AttachThreadInput(mine, theirs, TRUE);
    SetWindowPos(w, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    if (!(GetWindowLongPtrW(w, GWL_EXSTYLE) & WS_EX_TOOLWINDOW)) {
        SetWindowPos(w, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    }
    BringWindowToTop(w);
    SetForegroundWindow(w);
    SetFocus(w);
    if (theirs && theirs != mine) AttachThreadInput(mine, theirs, FALSE);
}

// Not ShowWindow: a program that was started hidden (agents and launchers do that) has its first
// ShowWindow call overridden, and a question nobody can see is never answered.
void rd_show_quietly(HWND w) {
    SetWindowPos(w, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

// ---------------------------------------------------------------------------------------------
// Displays
// ---------------------------------------------------------------------------------------------

typedef struct { RECT r[16]; HMONITOR h[16]; int n; } Monitors;

static BOOL CALLBACK on_monitor(HMONITOR m, HDC dc, LPRECT r, LPARAM user) {
    (void)dc;
    Monitors *ms = (Monitors *)user;
    if (ms->n < 16) { ms->r[ms->n] = *r; ms->h[ms->n] = m; ms->n++; }
    return TRUE;
}

// The primary display first (as on macOS, where index 0 is the main display), then the rest in
// the order Windows lists them.
static void monitors(Monitors *ms) {
    rd_init();
    ms->n = 0;
    EnumDisplayMonitors(NULL, NULL, on_monitor, (LPARAM)ms);
    for (int i = 1; i < ms->n; i++) {
        if (ms->r[i].left == 0 && ms->r[i].top == 0) {
            RECT r = ms->r[i]; HMONITOR h = ms->h[i];
            for (int k = i; k > 0; k--) { ms->r[k] = ms->r[k - 1]; ms->h[k] = ms->h[k - 1]; }
            ms->r[0] = r; ms->h[0] = h;
            break;
        }
    }
}

int rd_monitor_rect(uint32_t index, RECT *out) {
    Monitors ms; monitors(&ms);
    if ((int)index >= ms.n) return 0;
    *out = ms.r[index];
    return 1;
}

// 2 while the session is locked and the request comes from an agent (one that set a never list).
int redeye_agent_run = 0;
static int session_locked(void) {
    WTSINFOEXW *info = NULL;
    DWORD size = 0;
    int locked = 0;
    if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, WTSSessionInfoEx, (LPWSTR *)&info, &size) && info) {
        if (info->Level == 1) locked = info->Data.WTSInfoExLevel1.SessionFlags == WTS_SESSIONSTATE_LOCK;
        WTSFreeMemory(info);
    }
    return locked;
}
int32_t redeye_permission(void) { return (redeye_agent_run && session_locked()) ? 2 : 1; }
int32_t redeye_request_permission(void) { return 1; }

int32_t redeye_display_count(void) { Monitors ms; monitors(&ms); return ms.n; }

int32_t redeye_display_info(uint32_t index, int64_t *x, int64_t *y, int64_t *w, int64_t *h, double *scale) {
    RECT r;
    if (!rd_monitor_rect(index, &r)) return 1;
    *x = r.left; *y = r.top; *w = r.right - r.left; *h = r.bottom - r.top; *scale = 1.0;
    return 0;
}

uint32_t redeye_cursor_display(void) {
    Monitors ms; monitors(&ms);
    POINT p;
    if (!GetCursorPos(&p)) return 0;
    HMONITOR at = MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST);
    for (int i = 0; i < ms.n; i++) if (ms.h[i] == at) return (uint32_t)i;
    return 0;
}

// ---------------------------------------------------------------------------------------------
// Capture
// ---------------------------------------------------------------------------------------------

typedef struct { HDC screen, mem; const uint8_t *bits; uint8_t *buf; int64_t x, y, w, h; } Copy;

static int copy_screen(void *user) {
    Copy *c = (Copy *)user;
    int64_t x = c->x, y = c->y, w = c->w, h = c->h;
    HDC mem = c->mem, screen = c->screen;
    const uint8_t *bits = c->bits;
    int ok = 0;
    ok = BitBlt(mem, 0, 0, (int)w, (int)h, screen, (int)x, (int)y, SRCCOPY | CAPTUREBLT);
    GdiFlush();
    size_t n = (size_t)w * (size_t)h;
    for (size_t i = 0; ok && i < n; i++) {
        c->buf[i * 4 + 0] = bits[i * 4 + 2];
        c->buf[i * 4 + 1] = bits[i * 4 + 1];
        c->buf[i * 4 + 2] = bits[i * 4 + 0];
        c->buf[i * 4 + 3] = 255;
    }
    return ok;
}

// Captures a rectangle of the virtual screen into straight RGBA.
// 0 ok, 3 capture failed, 4 buffer too small.
int32_t redeye_grab(uint8_t *buf, size_t len, int64_t x, int64_t y, int64_t w, int64_t h,
                    uint32_t *out_w, uint32_t *out_h) {
    rd_init();
    if (w <= 0 || h <= 0) return 3;
    if ((uint64_t)w * (uint64_t)h * 4 > len) return 4;
    HDC screen = GetDC(NULL);
    if (!screen) return 3;
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO bi = {0};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = (LONG)w;
    bi.bmiHeader.biHeight = -(LONG)h;       // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    int ok = 0;
    if (mem && bmp && bits) {
        HGDIOBJ old = SelectObject(mem, bmp);
        Copy c = { screen, mem, (const uint8_t *)bits, buf, x, y, w, h };
        // Apps on the never-capture list are left out of the picture itself.
        ok = rd_grab_guarded(copy_screen, &c, buf, x, y, w, h);
        SelectObject(mem, old);
    }
    if (bmp) DeleteObject(bmp);
    if (mem) DeleteDC(mem);
    ReleaseDC(NULL, screen);
    if (!ok) return 3;
    *out_w = (uint32_t)w; *out_h = (uint32_t)h;
    return 0;
}

// ---------------------------------------------------------------------------------------------
// Clipboard
// ---------------------------------------------------------------------------------------------

// The few GDI+ calls needed to decode our own PNG for the bitmap clipboard format. GDI+ ships
// its C entry points without a C header, so they are declared here.
typedef struct { UINT32 version; void *debug_cb; BOOL no_thread; BOOL no_codecs; } GpStartup;
typedef struct { UINT width, height; INT stride; INT format; void *scan0; UINT_PTR reserved; } GpBits;
int WINAPI GdiplusStartup(ULONG_PTR *token, const GpStartup *in, void *out);
int WINAPI GdipCreateBitmapFromStream(IStream *s, void **bmp);
int WINAPI GdipGetImageWidth(void *img, UINT *w);
int WINAPI GdipGetImageHeight(void *img, UINT *h);
int WINAPI GdipBitmapLockBits(void *bmp, const void *rect, UINT flags, INT format, GpBits *out);
int WINAPI GdipBitmapUnlockBits(void *bmp, GpBits *bits);
int WINAPI GdipDisposeImage(void *img);
#define GP_FORMAT_32_ARGB 0x26200A

// Clipboard managers and remote desktops hold the clipboard for a moment after every change.
int rd_open_clipboard(void) {
    for (int i = 0; i < 40; i++) {
        if (OpenClipboard(NULL)) return 1;
        Sleep(50);
    }
    return 0;
}

// Builds a CF_DIB block (header + bottom-up BGRA rows) from PNG bytes. NULL on failure.
static HGLOBAL dib_from_png(const uint8_t *png, size_t len) {
    static ULONG_PTR token;
    if (!token) {
        GpStartup in = { 1, NULL, FALSE, FALSE };
        if (GdiplusStartup(&token, &in, NULL) != 0) { token = 0; return NULL; }
    }
    IStream *s = SHCreateMemStream(png, (UINT)len);
    if (!s) return NULL;
    void *bmp = NULL;
    HGLOBAL out = NULL;
    if (GdipCreateBitmapFromStream(s, &bmp) == 0 && bmp) {
        UINT w = 0, h = 0;
        GdipGetImageWidth(bmp, &w); GdipGetImageHeight(bmp, &h);
        GpBits bits = {0};
        if (w && h && GdipBitmapLockBits(bmp, NULL, 1, GP_FORMAT_32_ARGB, &bits) == 0) {
            size_t row = (size_t)w * 4;
            out = GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPINFOHEADER) + row * h);
            if (out) {
                BITMAPINFOHEADER *bh = (BITMAPINFOHEADER *)GlobalLock(out);
                memset(bh, 0, sizeof(*bh));
                bh->biSize = sizeof(*bh);
                bh->biWidth = (LONG)w; bh->biHeight = (LONG)h;
                bh->biPlanes = 1; bh->biBitCount = 32; bh->biCompression = BI_RGB;
                bh->biSizeImage = (DWORD)(row * h);
                uint8_t *dst = (uint8_t *)(bh + 1);
                for (UINT y = 0; y < h; y++) {
                    memcpy(dst + (size_t)(h - 1 - y) * row, (const uint8_t *)bits.scan0 + (size_t)y * bits.stride, row);
                }
                GlobalUnlock(out);
            }
            GdipBitmapUnlockBits(bmp, &bits);
        }
        GdipDisposeImage(bmp);
    }
    s->lpVtbl->Release(s);
    return out;
}

// Puts the shot on the clipboard as a bitmap (for every app) and as PNG (for apps that keep
// the exact bytes). 0 on success.
int32_t redeye_copy_png(const uint8_t *png, size_t len) {
    if (redeye_script_active()) return 0;               // a scripted run leaves the clipboard alone
    rd_init();
    HGLOBAL dib = dib_from_png(png, len);
    HGLOBAL raw = GlobalAlloc(GMEM_MOVEABLE, len);
    if (!dib || !raw) { if (dib) GlobalFree(dib); if (raw) GlobalFree(raw); return 1; }
    memcpy(GlobalLock(raw), png, len);
    GlobalUnlock(raw);
    if (!rd_open_clipboard()) { GlobalFree(dib); GlobalFree(raw); return 1; }
    EmptyClipboard();
    int ok = SetClipboardData(CF_DIB, dib) != NULL;
    if (!ok) GlobalFree(dib);
    UINT fmt = RegisterClipboardFormatW(L"PNG");
    if (!fmt || !SetClipboardData(fmt, raw)) GlobalFree(raw);
    CloseClipboard();
    return ok ? 0 : 1;
}

// ---------------------------------------------------------------------------------------------
// Files and time
// ---------------------------------------------------------------------------------------------

// Creates a folder and its parents. 0 when it exists afterwards.
int32_t redeye_ensure_dir(const uint8_t *path, size_t len) {
    wchar_t *w = rd_wide(path, len);
    if (!w) return 1;
    for (wchar_t *c = w; *c; c++) if (*c == L'/') *c = L'\\';
    wchar_t full[MAX_PATH * 2];
    DWORD n = GetFullPathNameW(w, MAX_PATH * 2, full, NULL);
    free(w);
    if (n == 0 || n >= MAX_PATH * 2) return 1;
    int rc = SHCreateDirectoryExW(NULL, full, NULL);
    if (rc == ERROR_SUCCESS || rc == ERROR_ALREADY_EXISTS || rc == ERROR_FILE_EXISTS) {
        DWORD a = GetFileAttributesW(full);
        return (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) ? 0 : 1;
    }
    return 1;
}

void redeye_local_time(RedeyeStamp *out) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    out->year = t.wYear; out->month = t.wMonth; out->day = t.wDay;
    out->hour = t.wHour; out->minute = t.wMinute; out->second = t.wSecond;
}

// ---------------------------------------------------------------------------------------------
// Windows on screen
// ---------------------------------------------------------------------------------------------

typedef struct { int64_t *out; size_t cap; int n; RECT mon; } WinList;

static BOOL CALLBACK on_window(HWND w, LPARAM user) {
    WinList *l = (WinList *)user;
    if ((size_t)(l->n + 1) * 4 > l->cap) return FALSE;
    if (!IsWindowVisible(w) || IsIconic(w)) return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if (pid == GetCurrentProcessId()) return TRUE;
    LONG_PTR ex = GetWindowLongPtrW(w, GWL_EXSTYLE);
    if (ex & (WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE)) return TRUE;
    DWORD cloaked = 0;                 // windows on other virtual desktops, suspended store apps
    if (SUCCEEDED(DwmGetWindowAttribute(w, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) return TRUE;
    wchar_t cls[64] = L"";
    GetClassNameW(w, cls, 64);
    if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW")) return TRUE;   // the desktop itself
    RECT r;
    if (FAILED(DwmGetWindowAttribute(w, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r)))) {
        if (!GetWindowRect(w, &r)) return TRUE;
    }
    RECT hit;
    if (!IntersectRect(&hit, &r, &l->mon)) return TRUE;
    if (hit.right - hit.left < 8 || hit.bottom - hit.top < 8) return TRUE;
    int64_t *o = l->out + (size_t)l->n * 4;
    o[0] = hit.left - l->mon.left; o[1] = hit.top - l->mon.top;
    o[2] = hit.right - hit.left;   o[3] = hit.bottom - hit.top;
    l->n++;
    return TRUE;
}

// Visible application windows, front to back, as x,y,w,h relative to display `index` and clipped
// to it. Returns how many were written (at most cap / 4).
int32_t redeye_windows(int64_t *out, size_t cap, uint32_t index) {
    WinList l = { out, cap, 0, {0} };
    if (!rd_monitor_rect(index, &l.mon)) return 0;
    EnumWindows(on_window, (LPARAM)&l);      // EnumWindows walks top-level windows in z-order
    return l.n;
}

// ---------------------------------------------------------------------------------------------
// The capture overlay
// ---------------------------------------------------------------------------------------------

#define RD_RED RGB(0xFF, 0x5A, 0x5F)
#define RD_INK RGB(0x10, 0x11, 0x14)

static struct {
    HWND wnd;
    HANDLE turn;                   // held while this is the one picker of the session
    int w, h;                      // size in pixels (window and frame)
    double s;                      // DPI scale for text and chrome
    HDC frame_dc, dim_dc, back_dc;
    HBITMAP frame_bmp, dim_bmp, back_bmp;
    HGDIOBJ frame_old, dim_old, back_old;
    HFONT font, mono;
    RedeyeEvent q[64];
    int q_head, q_len;
    int script_step;
    int down, right_down;
} g_ov;

static void ov_push(uint32_t kind, uint32_t key, double x, double y) {
    // A burst of pointer moves only needs its newest position.
    if (g_ov.q_len > 0 && (kind == EV_MOVE || kind == EV_DRAG)) {
        RedeyeEvent *last = &g_ov.q[(g_ov.q_head + g_ov.q_len - 1) % 64];
        if (last->kind == kind) { last->x = x; last->y = y; return; }
    }
    if (g_ov.q_len == 64) return;
    RedeyeEvent *e = &g_ov.q[(g_ov.q_head + g_ov.q_len) % 64];
    e->kind = kind; e->key = key; e->x = x; e->y = y;
    g_ov.q_len++;
}

static LRESULT CALLBACK ov_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        BitBlt(dc, ps.rcPaint.left, ps.rcPaint.top, ps.rcPaint.right - ps.rcPaint.left,
               ps.rcPaint.bottom - ps.rcPaint.top, g_ov.back_dc, ps.rcPaint.left, ps.rcPaint.top, SRCCOPY);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_SETCURSOR: SetCursor(LoadCursorW(NULL, IDC_CROSS)); return TRUE;
    case WM_MOUSEMOVE:
        ov_push(g_ov.down ? EV_DRAG : EV_MOVE, 0, (short)LOWORD(lp), (short)HIWORD(lp));
        return 0;
    case WM_LBUTTONDOWN:
        g_ov.down = 1; SetCapture(w);
        ov_push(EV_DOWN, 0, (short)LOWORD(lp), (short)HIWORD(lp));
        return 0;
    case WM_LBUTTONUP:
        if (g_ov.down) { g_ov.down = 0; ReleaseCapture(); ov_push(EV_UP, 0, (short)LOWORD(lp), (short)HIWORD(lp)); }
        return 0;
    // A right click cancels, so the mouse alone can always leave. On the release: closing on the
    // press would hand the release to the window below, which would open its menu.
    case WM_RBUTTONDOWN: g_ov.right_down = 1; return 0;
    case WM_RBUTTONUP:
        if (g_ov.right_down) ov_push(EV_KEY, KEY_ESCAPE, 0, 0);
        return 0;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) ov_push(EV_KEY, KEY_ESCAPE, 0, 0);
        else if (wp == VK_SPACE) ov_push(EV_KEY, KEY_SPACE, 0, 0);
        return 0;
    case WM_SYSKEYDOWN: return 0;   // swallow Alt combinations while frozen
    case WM_TIMER:
        // If another program kept the keyboard, Esc still has to cancel.
        if (GetForegroundWindow() != w && (GetAsyncKeyState(VK_ESCAPE) & 0x8000)) ov_push(EV_KEY, KEY_ESCAPE, 0, 0);
        return 0;
    case WM_CLOSE: ov_push(EV_KEY, KEY_ESCAPE, 0, 0); return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

static HBITMAP ov_dib(int w, int h, uint8_t **bits) {
    BITMAPINFO bi = {0};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    void *p = NULL;
    HBITMAP b = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &p, NULL, 0);
    *bits = (uint8_t *)p;
    return b;
}

static int ov_px(double v) { return (int)(v * g_ov.s + 0.5); }

static void ov_fill(HDC dc, int x, int y, int w, int h, COLORREF c) {
    RECT r = { x, y, x + w, y + h };
    HBRUSH b = CreateSolidBrush(c);
    FillRect(dc, &r, b);
    DeleteObject(b);
}

static void ov_frame(HDC dc, int x, int y, int w, int h, int t, COLORREF c) {
    ov_fill(dc, x, y, w, t, c); ov_fill(dc, x, y + h - t, w, t, c);
    ov_fill(dc, x, y, t, h, c); ov_fill(dc, x + w - t, y, t, h, c);
}

// A dark label with light text; returns its width.
static int ov_label(HDC dc, const wchar_t *text, HFONT font, int x, int y, int center) {
    HGDIOBJ old = SelectObject(dc, font);
    SIZE sz;
    GetTextExtentPoint32W(dc, text, (int)wcslen(text), &sz);
    int padx = ov_px(10), pady = ov_px(5);
    int w = sz.cx + padx * 2, h = sz.cy + pady * 2;
    if (center) x -= w / 2;
    if (x + w > g_ov.w - 4) x = g_ov.w - 4 - w;
    if (x < 4) x = 4;
    if (y + h > g_ov.h - 4) y = g_ov.h - 4 - h;
    if (y < 4) y = 4;
    ov_fill(dc, x, y, w, h, RD_INK);
    ov_frame(dc, x, y, w, h, 1, RGB(0x2A, 0x2D, 0x33));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    TextOutW(dc, x + padx, y + pady, text, (int)wcslen(text));
    SelectObject(dc, old);
    return w;
}

// Shown at the top of the next overlay, after room for a red square. Empty for an ordinary shot.
static wchar_t g_note[200];
void redeye_overlay_note(const uint8_t *text, size_t n) {
    wchar_t *t = n ? rd_wide(text, n) : NULL;
    g_note[0] = 0;
    if (t) _snwprintf(g_note, 199, L"      %s", t);
    free(t);
}

static void ov_render(int64_t x, int64_t y, int64_t w, int64_t h, double cx, double cy,
                      int64_t label_w, int64_t label_h) {
    HDC dc = g_ov.back_dc;
    BitBlt(dc, 0, 0, g_ov.w, g_ov.h, g_ov.dim_dc, 0, 0, SRCCOPY);
    if (w > 0 && h > 0) {
        BitBlt(dc, (int)x, (int)y, (int)w, (int)h, g_ov.frame_dc, (int)x, (int)y, SRCCOPY);
        int t = ov_px(1.5) < 1 ? 1 : ov_px(1.5);
        ov_frame(dc, (int)x - t, (int)y - t, (int)w + 2 * t, (int)h + 2 * t, t, RD_RED);
        wchar_t text[64];
        swprintf(text, 64, L"%lld \x00D7 %lld", (long long)label_w, (long long)label_h);
        int ly = (int)(y + h) + ov_px(8);
        if (ly + ov_px(30) > g_ov.h) ly = (int)y + ov_px(8);      // no room below: go inside
        ov_label(dc, text, g_ov.mono, (int)x, ly, 0);
    }
    if (cx >= 0 && cy >= 0) {
        // The loupe: the pixels around the pointer, enlarged, with the one under it outlined.
        const int cells = 17;
        int cell = ov_px(8) < 4 ? 4 : ov_px(8);
        int size = cells * cell;
        int lx = (int)cx + ov_px(22), ly = (int)cy + ov_px(22);
        if (lx + size + 4 > g_ov.w) lx = (int)cx - ov_px(22) - size;
        if (ly + size + 4 > g_ov.h) ly = (int)cy - ov_px(22) - size;
        ov_fill(dc, lx, ly, size, size, RD_INK);       // shows where the source runs off the screen
        SetStretchBltMode(dc, COLORONCOLOR);
        int sx = (int)cx - cells / 2, sy = (int)cy - cells / 2;
        int ox = 0, oy = 0, sw = cells, sh = cells;
        if (sx < 0) { ox = -sx; sw -= ox; sx = 0; }
        if (sy < 0) { oy = -sy; sh -= oy; sy = 0; }
        if (sx + sw > g_ov.w) sw = g_ov.w - sx;
        if (sy + sh > g_ov.h) sh = g_ov.h - sy;
        if (sw > 0 && sh > 0) {
            StretchBlt(dc, lx + ox * cell, ly + oy * cell, sw * cell, sh * cell, g_ov.frame_dc, sx, sy, sw, sh, SRCCOPY);
        }
        ov_frame(dc, lx - 2, ly - 2, size + 4, size + 4, 2, RGB(0x2A, 0x2D, 0x33));
        ov_frame(dc, lx + (cells / 2) * cell - 1, ly + (cells / 2) * cell - 1, cell + 2, cell + 2, 1, RD_RED);
    }
    // An agent asked for this shot: say who, what and why, next to the pointer.
    if (rd_request_active()) {
        POINT m = { (int)cx, (int)cy };
        if (cx < 0 || cy < 0) { GetCursorPos(&m); ScreenToClient(g_ov.wnd, &m); }   // magnifier off
        if (g_ov.script_step > 0 && (cx < 0 || cy < 0)) { m.x = 200; m.y = 200; }
        int loupe_right = m.x + ov_px(22) + 17 * (ov_px(8) < 4 ? 4 : ov_px(8)) + 4 <= g_ov.w;
        rd_request_draw(dc, g_ov.w, g_ov.h, m.x, m.y, loupe_right, g_ov.s);
    }
    // What this pick is for, when it is not an ordinary shot.
    if (g_note[0]) {
        int nw = ov_label(dc, g_note, g_ov.font, g_ov.w / 2, ov_px(48), 1);
        ov_fill(dc, g_ov.w / 2 - nw / 2 + ov_px(11), ov_px(48) + ov_px(11), ov_px(7), ov_px(7), RD_RED);
    }
    ov_label(dc, T("Drag an area     Click a window     Space  whole screen     Esc or right click  cancel"),
             g_ov.font, g_ov.w / 2, g_ov.h - ov_px(64), 1);
    InvalidateRect(g_ov.wnd, NULL, FALSE);
    UpdateWindow(g_ov.wnd);
}

// Opens the overlay on display `index`, showing the given RGBA frame.
// 0 ok, 1 no such display, 3 bad frame or no window, 4 another Redeye is picking already.
static void ov_free(void);
int32_t redeye_overlay_open(const uint8_t *rgba, size_t len, uint32_t pw, uint32_t ph, uint32_t index) {
    rd_init();
    if ((size_t)pw * ph * 4 > len || pw == 0 || ph == 0) return 3;
    RECT mon;
    if (!rd_monitor_rect(index, &mon)) return 1;
    memset(&g_ov, 0, sizeof(g_ov));
    // Two frozen screens on top of each other would each be in the other's way.
    g_ov.turn = CreateMutexW(NULL, FALSE, L"Local\\RedeyePicker");
    if (g_ov.turn && WaitForSingleObject(g_ov.turn, 0) == WAIT_TIMEOUT) { CloseHandle(g_ov.turn); g_ov.turn = NULL; return 4; }
    g_ov.w = (int)pw; g_ov.h = (int)ph;

    uint8_t *fb = NULL, *db = NULL, *bb = NULL;
    g_ov.frame_bmp = ov_dib(g_ov.w, g_ov.h, &fb);
    g_ov.dim_bmp = ov_dib(g_ov.w, g_ov.h, &db);
    g_ov.back_bmp = ov_dib(g_ov.w, g_ov.h, &bb);
    if (!fb || !db || !bb) { ov_free(); return 3; }
    size_t n = (size_t)pw * ph;
    for (size_t i = 0; i < n; i++) {
        uint8_t r = rgba[i * 4], g = rgba[i * 4 + 1], b = rgba[i * 4 + 2];
        fb[i * 4] = b; fb[i * 4 + 1] = g; fb[i * 4 + 2] = r; fb[i * 4 + 3] = 255;
        // Everything outside the selection is dimmed toward the graphite ink.
        db[i * 4] = (uint8_t)((b * 45 + 0x14 * 55) / 100);
        db[i * 4 + 1] = (uint8_t)((g * 45 + 0x11 * 55) / 100);
        db[i * 4 + 2] = (uint8_t)((r * 45 + 0x10 * 55) / 100);
        db[i * 4 + 3] = 255;
    }
    g_ov.frame_dc = CreateCompatibleDC(NULL); g_ov.frame_old = SelectObject(g_ov.frame_dc, g_ov.frame_bmp);
    g_ov.dim_dc = CreateCompatibleDC(NULL);   g_ov.dim_old = SelectObject(g_ov.dim_dc, g_ov.dim_bmp);
    g_ov.back_dc = CreateCompatibleDC(NULL);  g_ov.back_old = SelectObject(g_ov.back_dc, g_ov.back_bmp);

    static int registered;
    if (!registered) {
        WNDCLASSW wc = {0};
        wc.lpfnWndProc = ov_proc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.lpszClassName = L"RedeyeOverlay";
        wc.hCursor = LoadCursorW(NULL, IDC_CROSS);
        RegisterClassW(&wc);
        registered = 1;
    }
    g_ov.wnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"RedeyeOverlay", L"Redeye", WS_POPUP,
                               mon.left, mon.top, mon.right - mon.left, mon.bottom - mon.top,
                               NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (!g_ov.wnd) { ov_free(); return 3; }
    UINT dpi = GetDpiForWindow(g_ov.wnd);
    g_ov.s = dpi ? dpi / 96.0 : 1.0;
    g_ov.font = CreateFontW(-ov_px(13), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_ov.mono = CreateFontW(-ov_px(12), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Consolas");
    ov_render(0, 0, 0, 0, -1, -1, 0, 0);
    ShowWindow(g_ov.wnd, SW_SHOWNOACTIVATE);
    rd_bring_front(g_ov.wnd);
    SetTimer(g_ov.wnd, 1, 50, NULL);
    return 0;
}

// REDEYE_SELFTEST=drag|esc|space replays fixed input so the overlay can be exercised unattended.
static int ov_scripted(RedeyeEvent *ev) {
    char mode[16];
    DWORD n = GetEnvironmentVariableA("REDEYE_SELFTEST", mode, sizeof(mode));
    if (n == 0 || n >= sizeof(mode)) return 0;
    if (rd_request_active()) return 0;           // what an agent asks for is picked by the person
    rd_pump(150);
    int i = g_ov.script_step++;
    ev->kind = EV_NONE; ev->key = 0; ev->x = 0; ev->y = 0;
    if (!strcmp(mode, "drag")) {
        if (i == 0) { ev->kind = EV_MOVE; ev->x = 90; ev->y = 90; }
        else if (i == 1) { ev->kind = EV_DOWN; ev->x = 100; ev->y = 100; }
        else if (i == 2) { ev->kind = EV_DRAG; ev->x = 260; ev->y = 180; }
        else if (i == 3) { ev->kind = EV_DRAG; ev->x = 420; ev->y = 300; }
        else { ev->kind = EV_UP; ev->x = 420; ev->y = 300; }
    } else if (!strcmp(mode, "space")) {
        if (i == 0) { ev->kind = EV_MOVE; ev->x = 200; ev->y = 200; }
        else { ev->kind = EV_KEY; ev->key = KEY_SPACE; }
    } else {
        if (i == 0) { ev->kind = EV_MOVE; ev->x = 200; ev->y = 200; }
        else { ev->kind = EV_KEY; ev->key = KEY_ESCAPE; }
    }
    return 1;
}

// Blocks until the next input the core cares about.
void redeye_overlay_event(RedeyeEvent *ev) {
    if (ov_scripted(ev)) return;
    for (;;) {
        if (g_ov.q_len > 0) {
            *ev = g_ov.q[g_ov.q_head];
            g_ov.q_head = (g_ov.q_head + 1) % 64;
            g_ov.q_len--;
            return;
        }
        MSG m;
        BOOL got = GetMessageW(&m, NULL, 0, 0);
        if (got <= 0) { ev->kind = EV_KEY; ev->key = KEY_ESCAPE; ev->x = 0; ev->y = 0; return; }
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
}

// Redraws with a selection (w of 0 for none), the pointer position (x < 0 hides the loupe) and
// the size in pixels to print beside the selection.
void redeye_overlay_show(int64_t x, int64_t y, int64_t w, int64_t h, double cx, double cy,
                         int64_t label_w, int64_t label_h) {
    if (!g_ov.wnd) return;
    ov_render(x, y, w, h, cx, cy, label_w, label_h);
}

int rd_picking(void) { return g_ov.wnd != NULL; }

// Lets go of everything the overlay holds, however far opening it got.
static void ov_free(void) {
    if (g_ov.frame_dc) { SelectObject(g_ov.frame_dc, g_ov.frame_old); DeleteDC(g_ov.frame_dc); }
    if (g_ov.dim_dc) { SelectObject(g_ov.dim_dc, g_ov.dim_old); DeleteDC(g_ov.dim_dc); }
    if (g_ov.back_dc) { SelectObject(g_ov.back_dc, g_ov.back_old); DeleteDC(g_ov.back_dc); }
    HGDIOBJ all[] = { g_ov.frame_bmp, g_ov.dim_bmp, g_ov.back_bmp, g_ov.font, g_ov.mono };
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) if (all[i]) DeleteObject(all[i]);
    if (g_ov.turn) { ReleaseMutex(g_ov.turn); CloseHandle(g_ov.turn); }
    memset(&g_ov, 0, sizeof(g_ov));
}

void redeye_overlay_close(void) {
    if (!g_ov.wnd) return;
    KillTimer(g_ov.wnd, 1);
    if (GetCapture() == g_ov.wnd) ReleaseCapture();
    DestroyWindow(g_ov.wnd);
    ov_free();
    rd_pump(30);          // let the window actually leave the screen
}
