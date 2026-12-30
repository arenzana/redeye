// Lets the mark-up editor and the history bar run unattended, for tests and documentation pictures.
// REDEYE_CANVAS_SCRIPT names a file with one input per line: kind key mods ch x y, in points.
// When it runs out, the window closes. REDEYE_CANVAS_SNAPSHOT names a BMP file that always holds the
// last picture presented. With a script, no window is shown.
#pragma once
#include <stdint.h>
#include <stddef.h>

typedef struct { uint32_t kind, key, mods, ch; double x, y; } RedeyeInput;
enum { IN_NONE = 0, IN_DOWN = 1, IN_DRAG = 2, IN_UP = 3, IN_MOVE = 4, IN_KEY = 5, IN_TEXT = 6, IN_SIZE = 7, IN_CLOSE = 8, IN_WHEEL = 9 };

int redeye_script_active(void);
void redeye_script_next(RedeyeInput *ev, double scale);
void redeye_script_picture(const uint8_t *rgba, uint32_t w, uint32_t h);
