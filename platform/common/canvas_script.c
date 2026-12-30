#include "canvas_script.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static FILE *g_script;

int redeye_script_active(void) {
    const char *p = getenv("REDEYE_CANVAS_SCRIPT");
    return p && *p;
}

void redeye_script_next(RedeyeInput *ev, double scale) {
    memset(ev, 0, sizeof *ev);
    ev->kind = IN_CLOSE;
    if (!g_script) g_script = fopen(getenv("REDEYE_CANVAS_SCRIPT"), "r");
    char line[256];
    while (g_script && fgets(line, sizeof line, g_script)) {
        unsigned kind, key, mods, ch;
        double x, y;
        if (sscanf(line, "%u %u %u %u %lf %lf", &kind, &key, &mods, &ch, &x, &y) != 6) continue;
        ev->kind = kind; ev->key = key; ev->mods = mods; ev->ch = ch;
        ev->x = x * scale; ev->y = y * scale;
        return;
    }
}

static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

void redeye_script_picture(const uint8_t *rgba, uint32_t w, uint32_t h) {
    const char *path = getenv("REDEYE_CANVAS_SNAPSHOT");
    if (!path || !*path) return;
    FILE *f = fopen(path, "wb");
    if (!f) return;
    uint8_t head[54] = { 'B', 'M' };
    put32(head + 2, 54 + w * h * 4); put32(head + 10, 54); put32(head + 14, 40);
    put32(head + 18, w); put32(head + 22, h);
    head[26] = 1; head[28] = 32;
    put32(head + 34, w * h * 4);
    fwrite(head, 1, sizeof head, f);
    uint8_t *row = malloc((size_t)w * 4);
    for (uint32_t y = h; row && y-- > 0;) {
        const uint8_t *s = rgba + (size_t)y * w * 4;
        for (uint32_t x = 0; x < w; x++) { row[x * 4] = s[x * 4 + 2]; row[x * 4 + 1] = s[x * 4 + 1]; row[x * 4 + 2] = s[x * 4]; row[x * 4 + 3] = 255; }
        fwrite(row, 4, w, f);
    }
    free(row);
    fclose(f);
}
