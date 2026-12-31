// Self-update on Windows. The core decides when (src/update.blood); this file fetches, checks
// and installs. Included at the end of ui_win.c.
//
// An update is installed only when the downloaded zip has the SHA-256 the manifest names, and
// the redeye.exe inside reports exactly the announced version, higher than the running one.
// Windows builds carry no Authenticode signature yet, so the checksum, fetched over HTTPS from
// GitHub, is the check; SIGNER CHECK below marks where the signature check goes once they do.
#include <winhttp.h>
#include <bcrypt.h>
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")

// The folder this program runs from, without a trailing backslash. 0 on failure.
static int upd_dir(wchar_t *out, size_t cap) {
    DWORD n = GetModuleFileNameW(NULL, out, (DWORD)cap);
    if (!n || n >= cap) return 0;
    wchar_t *slash = wcsrchr(out, L'\\');
    if (!slash) return 0;
    *slash = 0;
    return 1;
}

static int upd_exists(const wchar_t *path) { return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES; }

// Deletes a folder and what is in it (one level of subfolders is all an update ever holds,
// but this goes as deep as it finds).
static void upd_remove_tree(const wchar_t *dir) {
    wchar_t pat[MAX_PATH * 2];
    wsprintfW(pat, L"%s\\*", dir);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            wchar_t p[MAX_PATH * 2];
            wsprintfW(p, L"%s\\%s", dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) upd_remove_tree(p);
            else { SetFileAttributesW(p, FILE_ATTRIBUTE_NORMAL); DeleteFileW(p); }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir);
}

// One Redeye at a time works on the files: a command can be updating while another one, or the app,
// starts. Takes the turn (1 when it is ours) or gives it back.
static int upd_turn(int take) {
    static HANDLE turn;
    if (!turn) turn = CreateMutexW(NULL, FALSE, L"Local\\RedeyeUpdate");
    if (!turn) return 0;
    if (!take) { ReleaseMutex(turn); return 1; }
    DWORD got = WaitForSingleObject(turn, 0);
    return got == WAIT_OBJECT_0 || got == WAIT_ABANDONED;
}

// A command that looks for an update keeps the turn until it ends, so that of two started at once only one
// asks, downloads and installs.
static int upd_alone(void) {
    static int mine;
    if (!g_msg && !mine) mine = upd_turn(1);
    return g_msg || mine;
}

// At start: remove what the last update left behind (the programs it replaced, which could not
// be deleted while they ran, and its work folder).
void rd_update_cleanup(void) {
    wchar_t dir[MAX_PATH * 2], p[MAX_PATH * 2];
    if (!upd_dir(dir, MAX_PATH * 2) || !upd_turn(1)) return;
    wsprintfW(p, L"%s\\redeye.exe.old", dir); DeleteFileW(p);
    wsprintfW(p, L"%s\\RedeyeApp.exe.old", dir); DeleteFileW(p);
    wsprintfW(p, L"%s\\.update", dir);
    if (upd_exists(p)) upd_remove_tree(p);
    upd_turn(0);
}

// Which download this copy takes, or nothing when it does not update itself: a folder it
// cannot write to, or a build inside a source checkout.
int64_t redeye_update_platform(uint8_t *out, size_t cap) {
    wchar_t dir[MAX_PATH * 2], p[MAX_PATH * 2], v[8];
    if (!upd_dir(dir, MAX_PATH * 2)) return 0;
    if (!GetEnvironmentVariableW(L"REDEYE_UPDATE_URL", v, 8) && GetLastError() == ERROR_ENVVAR_NOT_FOUND) {
        // dist\windows in a checkout: the folder two levels up holds .git or package.blood.
        wsprintfW(p, L"%s\\..\\..\\package.blood", dir);
        if (upd_exists(p)) return 0;
        wsprintfW(p, L"%s\\..\\..\\.git", dir);
        if (upd_exists(p)) return 0;
    }
    wsprintfW(p, L"%s\\.redeye-write-test", dir);
    HANDLE f = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    CloseHandle(f);
    if (!g_msg) rd_update_cleanup();          // the app does it when it starts; there may be no app
    const char *name = "windows_x86_64";
    size_t n = strlen(name);
    if (n > cap) return 0;
    memcpy(out, name, n);
    return (int64_t)n;
}

// GET over HTTPS (redirects followed). Plain http is allowed only to this computer, for tests.
// Returns a malloc'd body and its length, or NULL. `max` bounds the body; *too_big says it hit it.
static uint8_t *upd_fetch(const wchar_t *url, size_t max, size_t *len, int *too_big) {
    *len = 0; *too_big = 0;
    URL_COMPONENTS u = { sizeof(u) };
    wchar_t host[256], path[2048];
    u.lpszHostName = host; u.dwHostNameLength = 256;
    u.lpszUrlPath = path; u.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(url, 0, 0, &u)) return NULL;
    int secure = u.nScheme == INTERNET_SCHEME_HTTPS;
    if (!secure && wcscmp(host, L"127.0.0.1") && _wcsicmp(host, L"localhost")) return NULL;
    wchar_t agent[64];
    wsprintfW(agent, L"Redeye/%s (Windows; self-update)", g_version[0] ? g_version : L"0");
    uint8_t *body = NULL;
    static HINTERNET s;                       // kept: each new one would leave a handle behind
    if (!s) s = WinHttpOpen(agent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) s = WinHttpOpen(agent, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET c = NULL, r = NULL;
    if (!s) goto done;
    WinHttpSetTimeouts(s, 8000, 8000, 15000, 30000);
    c = WinHttpConnect(s, host, u.nPort, 0);
    if (!c) goto done;
    r = WinHttpOpenRequest(c, L"GET", path, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                           WINHTTP_FLAG_REFRESH | (secure ? WINHTTP_FLAG_SECURE : 0));
    if (!r) goto done;
    if (!WinHttpSendRequest(r, L"Accept: */*\r\n", (DWORD)-1, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) goto done;
    if (!WinHttpReceiveResponse(r, NULL)) goto done;
    DWORD status = 0, sl = sizeof(status);
    if (!WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &sl, WINHTTP_NO_HEADER_INDEX) || status != 200) goto done;
    size_t cap = 1 << 16, n = 0;
    body = malloc(cap);
    for (;;) {
        if (!body) break;
        DWORD got = 0;
        if (n + 65536 > cap) {
            cap *= 2;
            uint8_t *b2 = realloc(body, cap);
            if (!b2) { free(body); body = NULL; break; }
            body = b2;
        }
        if (!WinHttpReadData(r, body + n, 65536, &got)) { free(body); body = NULL; break; }
        if (!got) break;
        n += got;
        if (n > max) { *too_big = 1; free(body); body = NULL; break; }
    }
    if (body) *len = n;
done:
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    return body;
}

// The same in the app without keeping the person waiting: a server that does not answer can take half
// a minute. When they ask for something meanwhile, *stopped is set and the answer is left to itself.
typedef struct { wchar_t *url; size_t max, len; int big; uint8_t *body; volatile LONG users; } Fetch;

static void fetch_leave(Fetch *f) {
    if (InterlockedDecrement(&f->users)) return;
    free(f->url); free(f->body); free(f);
}

static DWORD WINAPI fetch_thread(void *user) {
    Fetch *f = (Fetch *)user;
    f->body = upd_fetch(f->url, f->max, &f->len, &f->big);
    fetch_leave(f);
    return 0;
}

static uint8_t *upd_fetch_aside(const wchar_t *url, size_t max, size_t *len, int *too_big, int *stopped) {
    *stopped = 0;
    Fetch *f = g_msg ? (Fetch *)calloc(1, sizeof(Fetch)) : NULL;
    if (f) { f->url = _wcsdup(url); f->max = max; f->users = 2; }
    HANDLE t = f && f->url ? CreateThread(NULL, 0, fetch_thread, f, 0, NULL) : NULL;
    if (!t) {
        if (f) { free(f->url); free(f); }
        return upd_fetch(url, max, len, too_big);
    }
    while (!*stopped && MsgWaitForMultipleObjects(1, &t, FALSE, INFINITE, QS_ALLINPUT) == WAIT_OBJECT_0 + 1) *stopped = person_waits();
    CloseHandle(t);
    uint8_t *body = NULL;
    *len = 0; *too_big = 0;
    if (!*stopped) { body = f->body; f->body = NULL; *len = f->len; *too_big = f->big; }
    fetch_leave(f);
    return body;
}

// Fetches a small text file. Returns its length, 0 when it could not be fetched, -1 when it
// does not fit, -2 when the person asked for something else meanwhile.
int64_t redeye_http_get(const uint8_t *url, size_t url_n, uint8_t *out, size_t cap) {
    wchar_t *wurl = upd_alone() ? rd_wide(url, url_n) : NULL;
    if (!wurl) return 0;
    size_t n = 0; int big = 0, stopped = 0;
    uint8_t *body = upd_fetch_aside(wurl, cap, &n, &big, &stopped);
    free(wurl);
    if (stopped) { SetTimer(g_msg, TIMER_CLEAR, clear_after(), NULL); return -2; }   // again later
    if (big) return -1;
    if (!body || !n) { free(body); return 0; }
    memcpy(out, body, n);
    free(body);
    return (int64_t)n;
}

// The SHA-256 of `data` as 64 lowercase hex digits. 0 on failure.
static int upd_sha256(const uint8_t *data, size_t len, char hex[65]) {
    BCRYPT_ALG_HANDLE alg = NULL;
    BCRYPT_HASH_HANDLE h = NULL;
    uint8_t digest[32];
    int ok = 0;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) != 0) return 0;
    if (BCryptCreateHash(alg, &h, NULL, 0, NULL, 0, 0) == 0) {
        size_t at = 0;
        ok = 1;
        while (at < len && ok) {
            ULONG part = (ULONG)(len - at > (1u << 30) ? (1u << 30) : len - at);
            ok = BCryptHashData(h, (PUCHAR)(data + at), part, 0) == 0;
            at += part;
        }
        if (ok) ok = BCryptFinishHash(h, digest, 32, 0) == 0;
        BCryptDestroyHash(h);
    }
    BCryptCloseAlgorithmProvider(alg, 0);
    if (!ok) return 0;
    static const char d[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) { hex[i * 2] = d[digest[i] >> 4]; hex[i * 2 + 1] = d[digest[i] & 15]; }
    hex[64] = 0;
    return 1;
}

// Runs a program hidden and waits for it. Returns its exit code, or -1. With `out`, collects
// what it prints (up to cap - 1 bytes).
static int upd_run(wchar_t *cmd, const wchar_t *cwd, DWORD wait_ms, char *out, size_t cap) {
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    HANDLE rd = NULL, wr = NULL;
    STARTUPINFOW si = { sizeof(si) };
    PROCESS_INFORMATION pi;
    if (out) {
        out[0] = 0;
        if (!CreatePipe(&rd, &wr, &sa, 0)) return -1;
        SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdOutput = wr;
        si.hStdError = wr;
        si.hStdInput = NULL;
    }
    if (!CreateProcessW(NULL, cmd, NULL, NULL, out ? TRUE : FALSE, CREATE_NO_WINDOW, NULL, cwd, &si, &pi)) {
        if (rd) CloseHandle(rd);
        if (wr) CloseHandle(wr);
        return -1;
    }
    if (wr) CloseHandle(wr);
    // Wait first: reading before it ends would wait as long as it does. What is asked for is a line,
    // which fits in the pipe.
    DWORD code = (DWORD)-1;
    if (WaitForSingleObject(pi.hProcess, wait_ms) != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 1);
    else GetExitCodeProcess(pi.hProcess, &code);
    if (out) {
        size_t n = 0;
        DWORD got = 0;
        while (n + 1 < cap && ReadFile(rd, out + n, (DWORD)(cap - 1 - n), &got, NULL) && got) n += got;
        out[n] = 0;
        CloseHandle(rd);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return (int)code;
}

// "1.2.3" as three numbers; anything after them ("-beta") is ignored.
static void upd_parts(const char *v, unsigned p[3]) {
    p[0] = p[1] = p[2] = 0;
    for (int i = 0; i < 3 && *v; i++) {
        while (*v >= '0' && *v <= '9') p[i] = p[i] * 10 + (unsigned)(*v++ - '0');
        if (*v != '.') break;
        v++;
    }
}

static int upd_newer(const char *remote, const char *local) {
    unsigned a[3], b[3];
    upd_parts(remote, a); upd_parts(local, b);
    for (int i = 0; i < 3; i++) { if (a[i] > b[i]) return 1; if (a[i] < b[i]) return 0; }
    return 0;
}

// Another program (a virus scanner, a backup) can hold a file for a moment: try for two seconds.
static BOOL upd_move(const wchar_t *from, const wchar_t *to, DWORD how) {
    for (int i = 0; ; i++) {
        if (MoveFileExW(from, to, how)) return TRUE;
        DWORD e = GetLastError();
        if (i == 20 || (e != ERROR_SHARING_VIOLATION && e != ERROR_ACCESS_DENIED)) return FALSE;
        Sleep(100);
    }
}

// Moves the new programs into place. The running ones cannot be overwritten, but they can be
// renamed: each goes aside as *.old (deleted at the next start). Everything is put back if any
// step fails. 1 when both moves worked.
static int upd_swap(const wchar_t *dir, const wchar_t *from) {
    static const wchar_t *const names[2] = { L"redeye.exe", L"RedeyeApp.exe" };
    wchar_t cur[2][MAX_PATH * 2], old[2][MAX_PATH * 2], neu[2][MAX_PATH * 2];
    int aside[2] = { 0, 0 }, in[2] = { 0, 0 }, ok = 1;
    for (int i = 0; i < 2 && ok; i++) {
        wsprintfW(cur[i], L"%s\\%s", dir, names[i]);
        wsprintfW(old[i], L"%s\\%s.old", dir, names[i]);
        wsprintfW(neu[i], L"%s\\%s", from, names[i]);
        if (!upd_exists(neu[i])) { ok = 0; break; }
        if (upd_exists(cur[i])) {
            DeleteFileW(old[i]);
            if (!upd_move(cur[i], old[i], MOVEFILE_REPLACE_EXISTING)) { ok = 0; break; }
            aside[i] = 1;
        }
        if (!upd_move(neu[i], cur[i], 0)) { ok = 0; break; }
        in[i] = 1;
    }
    if (!ok) {
        for (int i = 1; i >= 0; i--) {
            if (in[i]) DeleteFileW(cur[i]);
            if (aside[i]) upd_move(old[i], cur[i], MOVEFILE_REPLACE_EXISTING);
        }
    }
    return ok;
}

// Downloads the zip, checks it and puts both programs in place of the installed ones. The
// caller relaunches on 0. 1 download, 2 checksum, 3 unpack, 6 version, 7 could not replace,
// 8 the person asked for something else during the download.
static int32_t upd_install(const uint8_t *url, size_t url_n, const uint8_t *sha, size_t sha_n,
                              const uint8_t *version, size_t version_n) {
    wchar_t dir[MAX_PATH * 2], work[MAX_PATH * 2], zip[MAX_PATH * 2], from[MAX_PATH * 2], p[MAX_PATH * 2];
    char want[72], announced[32], have[32];
    if (!upd_dir(dir, MAX_PATH * 2) || sha_n >= sizeof(want) || version_n >= sizeof(announced)) return 7;
    for (size_t i = 0; i < sha_n; i++) want[i] = (char)(sha[i] >= 'A' && sha[i] <= 'F' ? sha[i] + 32 : sha[i]);
    want[sha_n] = 0;
    memcpy(announced, version, version_n); announced[version_n] = 0;
    WideCharToMultiByte(CP_UTF8, 0, g_version, -1, have, sizeof(have), NULL, NULL);

    wchar_t *wurl = rd_wide(url, url_n);
    if (!wurl) return 1;
    size_t n = 0; int big = 0, stopped = 0;
    uint8_t *data = upd_fetch_aside(wurl, 128u << 20, &n, &big, &stopped);
    free(wurl);
    if (stopped) { SetTimer(g_msg, TIMER_CLEAR, clear_after(), NULL); return 8; }
    if (!data || !n) { free(data); return 1; }
    char hex[65];
    if (!upd_sha256(data, n, hex) || strcmp(hex, want)) { free(data); return 2; }

    // Unpack inside the install folder, so the swap stays on one volume.
    wsprintfW(work, L"%s\\.update", dir);
    if (upd_exists(work)) upd_remove_tree(work);
    if (!CreateDirectoryW(work, NULL)) { free(data); return 3; }
    SetFileAttributesW(work, FILE_ATTRIBUTE_HIDDEN);
    wsprintfW(zip, L"%s\\update.zip", work);
    HANDLE f = CreateFileW(zip, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD wrote = 0;
    int saved = f != INVALID_HANDLE_VALUE && WriteFile(f, data, (DWORD)n, &wrote, NULL) && wrote == n;
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    free(data);
    if (!saved) { upd_remove_tree(work); return 3; }
    // tar.exe (bsdtar) ships with Windows 10 1803 and later and reads zip files.
    wchar_t sys[MAX_PATH], cmd[MAX_PATH * 3];
    GetSystemDirectoryW(sys, MAX_PATH);
    wsprintfW(cmd, L"\"%s\\tar.exe\" -xf update.zip", sys);
    if (upd_run(cmd, work, 60000, NULL, 0) != 0) { upd_remove_tree(work); return 3; }
    // The programs sit at the top of the zip, or in one folder.
    lstrcpynW(from, work, MAX_PATH * 2);
    wsprintfW(p, L"%s\\redeye.exe", from);
    if (!upd_exists(p)) {
        wsprintfW(p, L"%s\\*", work);
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(p, &fd);
        int found = 0;
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.') continue;
                wsprintfW(from, L"%s\\%s", work, fd.cFileName);
                wsprintfW(p, L"%s\\redeye.exe", from);
                if (upd_exists(p)) { found = 1; break; }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        if (!found) { upd_remove_tree(work); return 3; }
    }
    wsprintfW(p, L"%s\\RedeyeApp.exe", from);
    if (!upd_exists(p)) { upd_remove_tree(work); return 3; }

    // SIGNER CHECK: once Windows builds are signed, verify here (WinVerifyTrust on both files
    // in `from`, and that the signer is the one this copy was signed by) and return 4 when not.

    // The new command line program says which version it is: it must be the announced one, and
    // newer than this one.
    char said[128];
    wsprintfW(cmd, L"\"%s\\redeye.exe\" version", from);
    if (upd_run(cmd, from, 15000, said, sizeof(said)) != 0) { upd_remove_tree(work); return 6; }
    char expect[64];
    wsprintfA(expect, "redeye %s", announced);
    size_t sl = strlen(said);
    while (sl && (said[sl - 1] == '\n' || said[sl - 1] == '\r' || said[sl - 1] == ' ')) said[--sl] = 0;
    if (strcmp(said, expect) || !upd_newer(announced, have)) { upd_remove_tree(work); return 6; }

    int ok = upd_swap(dir, from);
    upd_remove_tree(work);
    return ok ? 0 : 7;
}

int32_t redeye_update_install(const uint8_t *url, size_t url_n, const uint8_t *sha, size_t sha_n,
                              const uint8_t *version, size_t version_n) {
    if (!upd_turn(1)) return 7;               // another Redeye is updating right now
    int32_t rc = upd_install(url, url_n, sha, sha_n, version, version_n);
    upd_turn(0);
    return rc;
}
