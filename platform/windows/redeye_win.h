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
void rd_pump(DWORD ms);
void rd_bring_front(HWND w);
int rd_monitor_rect(uint32_t index, RECT *out);

void redeye_post_action(uint32_t action, int32_t only_if_idle);

#endif
