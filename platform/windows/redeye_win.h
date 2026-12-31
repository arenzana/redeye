// Shared between the Windows host files.
#ifndef REDEYE_WIN_H
#define REDEYE_WIN_H

#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

void rd_init(void);
wchar_t *rd_wide(const uint8_t *p, size_t len);
// The text for `english` (a string literal) in the current language, as UTF-16. Never NULL;
// the pointer stays valid for the life of the program.
const wchar_t *rd_tr(const char *english);
#define T(s) rd_tr(s)
const char *redeye_tr(const char *english);
void rd_pump(DWORD ms);
void rd_bring_front(HWND w);
int rd_monitor_rect(uint32_t index, RECT *out);
int rd_picking(void);                  // the capture overlay is open
int rd_open_clipboard(void);           // waits a little while another program holds it; 1 when open
int32_t redeye_tell(const uint8_t *text, size_t n);  // says it where the person sees it; 0: print it
void rd_show_quietly(HWND w);          // shows a window without taking the keyboard

void rd_scroll_running(int on);        // keeps the previews off the screen while a scrolling capture runs
void rd_scroll_watch(HANDLE process);  // brings them back when it ends; takes over the handle

void redeye_post_action(uint32_t action, int32_t only_if_idle);

// agent_win.c
int rd_save_png(HBITMAP bmp, const wchar_t *path);
int rd_request_active(void);
void rd_request_draw(HDC dc, int bw, int bh, int px, int py, int loupe_right, double s);
int rd_grab_guarded(int (*copy)(void *), void *user, uint8_t *rgba, int64_t x, int64_t y, int64_t w, int64_t h);

#endif
