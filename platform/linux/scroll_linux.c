// Scrolling capture on Linux: a thin frame around the area and a small bar with Done and Cancel, both
// layer-shell surfaces. The frame lets clicks and scrolling through. Wayland has no way to leave a
// surface out of a screen copy, so both stay outside the area; see `inside` for when they cannot.
// There is no Esc: Wayland gives keys to the app in front, and taking them would stop the person
// from scrolling with the keyboard.
#define _GNU_SOURCE
#include <cairo.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-client.h>

#include "protocols/viewporter.h"
#include "protocols/wlr-layer-shell-unstable-v1.h"
#include "redeye_linux.h"

#define T(english) redeye_tr(english)
#define BAR_H 48
#define GAP 12
#define STRIP (BAR_H + 2 * 8)     // what the bar takes from the area when it has to be inside

typedef struct { struct wl_surface *surf; struct zwlr_layer_surface_v1 *layer; struct wp_viewport *view; int w, h, configured; } Panel;

static struct {
    int open, state, out;
    int64_t x, y, w, h;           // the area, in points of its display
    // No room for the bar around the area, on any display: it sits on the area's bottom edge, and
    // the frames leave that strip out. The last frame, after the bar is gone, takes the area's
    // bottom instead of its top, so what the strip hid is still joined on.
    int inside, last;
    Panel frame, bar;
    double done_x, done_w, cancel_x, cancel_w;
    int hover, down;
    char note[256];
    int lost;
} sc;

void rl_scroll_adjust(int64_t *y, int64_t *h) {
    if (!sc.inside) return;
    if (sc.last) *y += STRIP;
    *h -= STRIP;
}

static void bar_paint(cairo_t *cr) {
    rl_panel(cr, sc.bar.w, BAR_H);
    rl_text(cr, sc.note, 16, 15, 13, 0, sc.lost ? 0xFF8A8E : 0xE6E8EC);
    rl_button(cr, T("Done"), sc.done_x, 10, sc.done_w, 28, 1, sc.hover == 1, sc.down == 1);
    rl_button(cr, T("Cancel"), sc.cancel_x, 10, sc.cancel_w, 28, 0, sc.hover == 2, sc.down == 2);
}
static void frame_paint(cairo_t *cr) {
    // Two points wide, and a point clear of the area so that rounding cannot put it in a frame.
    cairo_set_source_rgb(cr, 1, 0x5A / 255.0, 0x5F / 255.0);
    cairo_set_line_width(cr, 2);
    cairo_rectangle(cr, (double)sc.x - 2, (double)sc.y - 2, (double)sc.w + 4, (double)sc.h + 4);
    cairo_stroke(cr);
}
static void panel_draw(Panel *p) {
    if (!p->surf || !p->configured) return;
    double s = rl_output_scale(sc.out);
    if (!p->view) s = ceil(s - 0.01);
    int w = (int)lround(p->w * s), h = (int)lround(p->h * s);
    cairo_surface_t *cs = NULL;
    struct wl_buffer *b = rl_buffer(w, h, &cs);
    if (!b) return;
    cairo_t *cr = cairo_create(cs);
    cairo_scale(cr, s, s);
    if (p == &sc.bar) bar_paint(cr); else frame_paint(cr);
    cairo_destroy(cr);
    cairo_surface_flush(cs);
    cairo_surface_destroy(cs);
    if (p->view) wp_viewport_set_destination(p->view, p->w, p->h); else wl_surface_set_buffer_scale(p->surf, (int32_t)s);
    wl_surface_attach(p->surf, b, 0, 0);
    wl_surface_damage_buffer(p->surf, 0, 0, w, h);
    wl_surface_commit(p->surf);
    wl_display_flush(rl_dpy);
}
static void configure(void *d, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h) {
    Panel *p = d;
    zwlr_layer_surface_v1_ack_configure(l, serial);
    if (w > 0 && h > 0) { p->w = (int)w; p->h = (int)h; }
    p->configured = 1;
    panel_draw(p);
}
static void closed(void *d, struct zwlr_layer_surface_v1 *l) { (void)l; if (d == &sc.bar && !sc.state) sc.state = 2; }
static const struct zwlr_layer_surface_v1_listener listener = { configure, closed };

static void pointer(void *ud, int kind, double x, double y, uint32_t button, uint32_t serial) {
    (void)ud; (void)serial;
    if (kind == RL_WHEEL) return;
    int at = 0;
    if (kind != RL_LEAVE && y >= 10 && y < 38) {
        if (x >= sc.done_x && x < sc.done_x + sc.done_w) at = 1;
        if (x >= sc.cancel_x && x < sc.cancel_x + sc.cancel_w) at = 2;
    }
    int hover = sc.hover, down = sc.down;
    sc.hover = at;
    if (kind == RL_LEAVE) sc.down = 0;
    if (kind == RL_DOWN && button == 0x110) sc.down = at;
    if (kind == RL_UP && button == 0x110) { if (sc.down && sc.down == at) sc.state = at; sc.down = 0; }
    if (hover != sc.hover || down != sc.down) panel_draw(&sc.bar);
}

static void panel_open(Panel *p, int out, const char *name) {
    p->surf = wl_compositor_create_surface(rl_comp);
    if (rl_viewporter) p->view = wp_viewporter_get_viewport(rl_viewporter, p->surf);
    p->layer = zwlr_layer_shell_v1_get_layer_surface(rl_layer_shell, p->surf, rl_out[out].out, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, name);
    zwlr_layer_surface_v1_add_listener(p->layer, &listener, p);
    zwlr_layer_surface_v1_set_exclusive_zone(p->layer, -1);   // positions count from the display's edge
    zwlr_layer_surface_v1_set_keyboard_interactivity(p->layer, 0);
}
static void panel_close(Panel *p) {
    if (!p->surf) return;
    rl_input_remove(p->surf);
    if (p->view) wp_viewport_destroy(p->view);
    zwlr_layer_surface_v1_destroy(p->layer);
    wl_surface_destroy(p->surf);
    memset(p, 0, sizeof *p);
}
static void settle(int ms) { for (uint64_t end = rl_now() + (uint64_t)ms, t; (t = rl_now()) < end;) if (rl_pump((int)(end - t)) < 0) break; }

// `x`..`h` is the area in points from the display's top left. 0 ok, 1 it cannot be shown here.
int32_t redeye_scroll_open(int64_t x, int64_t y, int64_t w, int64_t h, uint32_t index) {
    memset(&sc, 0, sizeof sc);
    sc.x = x; sc.y = y; sc.w = w; sc.h = h; sc.out = (int)index;
    const char *start = T("Scroll slowly through the area"), *lost = T("Too fast: scroll back a little");
    snprintf(sc.note, sizeof sc.note, "%s", start);
    double tw = ceil(fmax(rl_text_width(start, 13, 0), rl_text_width(lost, 13, 0)));
    sc.done_x = 16 + tw + 14; sc.done_w = rl_button_width(T("Done"));
    sc.cancel_x = sc.done_x + sc.done_w + 8; sc.cancel_w = rl_button_width(T("Cancel"));
    int bw = (int)ceil(sc.cancel_x + sc.cancel_w + 10);
    sc.bar.w = bw; sc.bar.h = BAR_H;

    const char *shot = getenv("REDEYE_SCROLL_SNAPSHOT");
    if (shot) {
        cairo_surface_t *cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, bw * 2, BAR_H * 2);
        cairo_t *cr = cairo_create(cs);
        cairo_scale(cr, 2, 2);
        bar_paint(cr);
        cairo_destroy(cr);
        cairo_surface_write_to_png(cs, shot);
        cairo_surface_destroy(cs);
    }
    if (getenv("REDEYE_ONBOARD_HIDDEN")) { sc.state = 2; return 0; }
    if (rl_ensure() || !rl_layer_shell || index >= (uint32_t)rl_nout) return 1;

    // Under the area, else above it, else beside it, else on another display, else inside it.
    RlOutput *o = &rl_out[index];
    int64_t bx = x + w / 2 - bw / 2, by = y + h + GAP;
    int bar_out = (int)index;
    if (by + BAR_H + 4 > o->lh) by = y - GAP - BAR_H;
    if (by < 4) {
        by = y + h - BAR_H - 8;
        if (by + BAR_H + 4 > o->lh) by = o->lh - BAR_H - 4;
        if (x + w + GAP + bw + 4 <= o->lw) bx = x + w + GAP;
        else if (x - GAP - bw >= 4) bx = x - GAP - bw;
        else if (rl_nout > 1) {
            bar_out = index == 0 ? 1 : 0;
            bx = rl_out[bar_out].lw / 2 - bw / 2; by = rl_out[bar_out].lh - BAR_H - 40;
        } else if (h > STRIP * 3) { sc.inside = 1; by = y + h - BAR_H - 8; }
        else return 1;
    }
    if (bx + bw + 4 > rl_out[bar_out].lw) bx = rl_out[bar_out].lw - bw - 4;
    if (bx < 4) bx = 4;

    panel_open(&sc.frame, (int)index, "redeye-scroll-frame");
    zwlr_layer_surface_v1_set_anchor(sc.frame.layer, 15);
    struct wl_region *none = wl_compositor_create_region(rl_comp);
    wl_surface_set_input_region(sc.frame.surf, none);
    wl_region_destroy(none);
    sc.frame.w = o->lw; sc.frame.h = o->lh;
    wl_surface_commit(sc.frame.surf);

    panel_open(&sc.bar, bar_out, "redeye-scroll-bar");
    zwlr_layer_surface_v1_set_size(sc.bar.layer, (uint32_t)bw, BAR_H);
    zwlr_layer_surface_v1_set_anchor(sc.bar.layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
    zwlr_layer_surface_v1_set_margin(sc.bar.layer, (int32_t)by, 0, 0, (int32_t)bx);
    rl_input_add(sc.bar.surf, pointer, NULL, NULL, "default");
    wl_surface_commit(sc.bar.surf);
    sc.open = 1;
    // The picker may still be fading out (Hyprland animates layers): it must not be in the first frame.
    settle(450);
    return sc.bar.configured ? 0 : 1;
}

void redeye_scroll_show(uint32_t height, int32_t lost) {
    char note[256];
    if (lost) snprintf(note, sizeof note, "%s", T("Too fast: scroll back a little"));
    else snprintf(note, sizeof note, "%u px", height);
    if (!strcmp(note, sc.note) && sc.lost == (lost != 0)) return;
    memcpy(sc.note, note, sizeof note);
    sc.lost = lost != 0;
    panel_draw(&sc.bar);
}

int32_t redeye_scroll_poll(uint32_t wait_ms) {
    uint64_t end = rl_now() + wait_ms, now;
    if (sc.open) {
        do {
            now = rl_now();
            if (sc.state || rl_pump(now < end ? (int)(end - now) : 0) < 0) break;
        } while (rl_now() < end);
    }
    if (sc.state == 1 && sc.inside && !sc.last) {
        panel_close(&sc.bar);
        wl_display_roundtrip(rl_dpy);
        settle(450);
        sc.last = 1;
    }
    return sc.state;
}

void redeye_scroll_close(void) {
    if (sc.open) { panel_close(&sc.bar); panel_close(&sc.frame); wl_display_roundtrip(rl_dpy); }
    memset(&sc, 0, sizeof sc);
}
