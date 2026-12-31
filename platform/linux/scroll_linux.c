// Scrolling capture on Linux: a thin frame around the area and a panel beside it that the core paints
// (src/scroll.blood), both layer-shell surfaces, or on GNOME windows that Redeye's extension places. The frame lets clicks and scrolling through. Wayland has no way to leave a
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
#include "../common/canvas_script.h"

#define BAR_H 48
#define GAP 12
#define STRIP (BAR_H + 2 * 8)     // what the bar takes from the area when it has to be inside

typedef struct { struct wl_surface *surf; struct zwlr_layer_surface_v1 *layer; RlPlain plain; struct wp_viewport *view; int w, h, configured; } Panel;

static struct {
    int open, out, bar_out;
    int full, px, py;             // the panel with the picture, not the small bar; where it is
    int64_t x, y, w, h;           // the area, in points of its display
    int fx, fy;                   // where the frame's surface starts on that display
    // No room for the bar around the area, on any display: it sits on the area's bottom edge, and
    // the frames leave that strip out. The last frame, after the bar is gone, takes the area's
    // bottom instead of its top, so what the strip hid is still joined on.
    int inside, last;
    RlRoom room;                  // what the panel can use of its display
    int growing;                  // a new size was asked for: nothing is drawn until the core has painted it
    Panel frame, bar;
    uint8_t *pic;                 // what the core painted last, for a surface that is configured late
    int pic_w, pic_h;
} sc;

static int sc_held;               // the app's previews are kept away
static void unhold(void) { if (sc_held) { sc_held = 0; rl_previews_back(); } }
void rl_scroll_adjust(int64_t *y, int64_t *h) {
    if (!sc.inside) return;
    if (sc.last) *y += STRIP;
    *h -= STRIP;
}

static RedeyeInput g_queue[64];
static int g_head, g_count;
static double g_scale = 2;
static int g_fixed_w, g_fixed_h, g_fixed_full;
static void push(uint32_t kind, double x, double y) {
    if (g_count && kind == IN_MOVE && g_queue[(g_head + g_count - 1) % 64].kind == IN_MOVE) g_count--;
    if (g_count < 64) g_queue[(g_head + g_count++) % 64] = (RedeyeInput){ .kind = kind, .x = x * g_scale, .y = y * g_scale };
}

static void bar_paint(cairo_t *cr, double s) {
    rl_panel(cr, sc.bar.w, sc.bar.h);
    if (!sc.pic) return;
    cairo_surface_t *im = cairo_image_surface_create_for_data(sc.pic, CAIRO_FORMAT_RGB24, sc.pic_w, sc.pic_h, sc.pic_w * 4);
    // Inside the panel's rounded edge.
    double r = 9, w = sc.bar.w - 1, h = sc.bar.h - 1;
    cairo_new_path(cr);
    cairo_arc(cr, w - r, 1 + r, r, -M_PI / 2, 0); cairo_arc(cr, w - r, h - r, r, 0, M_PI / 2);
    cairo_arc(cr, 1 + r, h - r, r, M_PI / 2, M_PI); cairo_arc(cr, 1 + r, 1 + r, r, M_PI, 1.5 * M_PI);
    cairo_close_path(cr);
    cairo_clip(cr);
    cairo_scale(cr, 1 / s, 1 / s);
    cairo_set_source_surface(cr, im, 0, 0);
    cairo_paint(cr);
    cairo_surface_destroy(im);
}
void redeye_scroll_close(void);
static void frame_paint(cairo_t *cr) {
    // Two points wide, and a point clear of the area so that rounding cannot put it in a frame.
    cairo_set_source_rgb(cr, 1, 0x5A / 255.0, 0x5F / 255.0);
    cairo_set_line_width(cr, 2);
    cairo_rectangle(cr, (double)(sc.x - sc.fx) - 2, (double)(sc.y - sc.fy) - 2, (double)sc.w + 4, (double)sc.h + 4);
    cairo_stroke(cr);
}
static void panel_draw(Panel *p) {
    if (!p->surf || !p->configured || (p == &sc.bar && sc.growing)) return;
    double s = rl_output_scale(p == &sc.bar ? sc.bar_out : sc.out);
    if (!p->view) s = ceil(s - 0.01);
    int w = (int)lround(p->w * s), h = (int)lround(p->h * s);
    cairo_surface_t *cs = NULL;
    struct wl_buffer *b = rl_buffer(w, h, &cs);
    if (!b) return;
    cairo_t *cr = cairo_create(cs);
    cairo_scale(cr, s, s);
    if (p == &sc.bar) bar_paint(cr, s); else frame_paint(cr);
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
static void plain_sized(RlPlain *plain, int w, int h) {
    (void)w; (void)h;
    Panel *p = plain == &sc.bar.plain ? &sc.bar : &sc.frame;
    p->configured = 1;
    panel_draw(p);
}
static void plain_closed(RlPlain *plain) { if (plain == &sc.bar.plain) push(IN_CLOSE, 0, 0); }
static void closed(void *d, struct zwlr_layer_surface_v1 *l) { (void)l; if (d == &sc.bar) push(IN_CLOSE, 0, 0); }
static const struct zwlr_layer_surface_v1_listener listener = { configure, closed };

static void pointer(void *ud, int kind, double x, double y, uint32_t button, uint32_t serial) {
    (void)ud; (void)serial;
    if (kind == RL_WHEEL) return;
    if (kind == RL_LEAVE) { push(IN_MOVE, -1, -1); return; }
    if ((kind == RL_DOWN || kind == RL_UP) && button != 0x110) return;
    push(kind == RL_DOWN ? IN_DOWN : kind == RL_UP ? IN_UP : IN_MOVE, x, y);
}

static void panel_open(Panel *p, int out, const char *name) {
    p->surf = wl_compositor_create_surface(rl_comp);
    if (rl_viewporter) p->view = wp_viewporter_get_viewport(rl_viewporter, p->surf);
    if (!rl_layer_shell) return;
    p->layer = zwlr_layer_shell_v1_get_layer_surface(rl_layer_shell, p->surf, rl_out[out].out, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, name);
    zwlr_layer_surface_v1_add_listener(p->layer, &listener, p);
    zwlr_layer_surface_v1_set_exclusive_zone(p->layer, -1);   // positions count from the display's edge
    zwlr_layer_surface_v1_set_keyboard_interactivity(p->layer, 0);
}
// On GNOME: the extension is asked for the place, then the window is made, known by its title.
static int g_run;
static int panel_put(const Panel *p, int out, int x, int y) {
    char title[48];
    snprintf(title, sizeof title, "Redeye scrolling %s %d", p == &sc.bar ? "panel" : "frame", g_run);
    return rl_shell_place(title, out, x, y);
}
static int panel_window(Panel *p, int out, int x, int y) {
    if (!panel_put(p, out, x, y)) return 0;
    char title[48];
    snprintf(title, sizeof title, "Redeye scrolling %s %d", p == &sc.bar ? "panel" : "frame", g_run);
    rl_plain_open(&p->plain, p->surf, title, p->w, p->h, NULL, 1, plain_sized, plain_closed);
    return 1;
}
static void panel_close(Panel *p) {
    if (!p->surf) return;
    rl_input_remove(p->surf);
    if (p->configured) { p->configured = 0; rl_vanish(p->surf, p->view); }
    if (p->view) wp_viewport_destroy(p->view);
    if (p->layer) zwlr_layer_surface_v1_destroy(p->layer);
    rl_plain_close(&p->plain);
    wl_surface_destroy(p->surf);
    memset(p, 0, sizeof *p);
}
static void settle(int ms) { for (uint64_t end = rl_now() + (uint64_t)ms, t; (t = rl_now()) < end;) if (rl_pump((int)(end - t)) < 0) break; }

// The frame and the panel have to stay clear of the area, and without layer-shell (GNOME) no program
// can say where its windows go, unless Redeye's extension is there. Asked first, so that nobody grants a permission for nothing.
int32_t redeye_scroll_ready(void) {
    static int held = -2;
    if (redeye_script_active() || rl_ensure()) return 0;
    if (rl_layer_shell || rl_shell_here() == 1) {
        if (held < 0) held = rl_only_one("scroll");
        if (held != -1) return 0;
        rl_tell("Scrolling capture is already running");
        return 1;
    }
    if (rl_ext_state(NULL) != RL_EXT_NONE) {
        rl_tell("Scrolling capture needs Redeye's GNOME extension. The switch is in Redeye's Settings.");
        return 1;
    }
    rl_tell("Scrolling capture does not work on this desktop: it lets no app place its windows beside the area");
    return 1;
}

// `x`..`h` is the area in points from the display's top left; see src/host.blood for the rest.
int32_t redeye_scroll_open(int64_t x, int64_t y, int64_t w, int64_t h, uint32_t index,
                           uint32_t fw, uint32_t fh, uint32_t bw, uint32_t bh) {
    memset(&sc, 0, sizeof sc);
    g_head = g_count = 0;
    sc.x = x; sc.y = y; sc.w = w; sc.h = h; sc.out = sc.bar_out = (int)index;
    if (redeye_script_active()) {
        const char *small = getenv("REDEYE_SCROLL_SMALL");
        g_scale = 2; g_fixed_w = (int)(small ? bw : fw); g_fixed_h = (int)(small ? bh : fh);
        g_fixed_full = !small;
        return small ? 2 : 1;
    }
    if (rl_ensure() || index >= (uint32_t)rl_nout) return 0;
    // What GNOME's panels leave free: they are in front of ordinary windows. Elsewhere all of it.
    RlRoom room[RL_MAX_OUTPUTS];
    for (int i = 0; i < rl_nout; i++) room[i] = (RlRoom){ 0, 0, (int)rl_out[i].lw, (int)rl_out[i].lh };
    if (!rl_layer_shell && !rl_shell_rooms(room)) return 0;
    // For all of it, not only for each frame: they would flicker.
    if (!sc_held) { sc_held = 1; rl_previews_hide(); }
    if (!rl_screen_copy()) {
        const char *why = rl_cast_open((int)index);
        if (why) { unhold(); rl_tell(why); return -1; }
        // The person may have taken a while to allow it.
        rl_previews_hide(); rl_previews_back();
    }

    // The panel cannot be left out of a screen copy, so it never covers the area: beside it, else on
    // another display. Without either, the small bar: under the area, above it, or on its bottom edge.
    RlOutput *o = &rl_out[index];
    const RlRoom *r = &room[index];
    int full = 1;
    int64_t pw = fw, ph = (int64_t)fh < r->h - 16 ? (int64_t)fh : r->h - 16, px, py = y;
    if (x + w + GAP + pw + 4 <= r->x + r->w) px = x + w + GAP;
    else if (x - GAP - pw >= r->x + 4) px = x - GAP - pw;
    else if (rl_nout > 1) {
        sc.bar_out = index == 0 ? 1 : 0;
        r = &room[sc.bar_out];
        if (ph > r->h - 16) ph = r->h - 16;
        px = r->x + r->w / 2 - pw / 2; py = r->y + r->h / 2 - ph / 2;
    } else {
        full = 0;
        pw = bw; ph = BAR_H;
        px = x + w / 2 - pw / 2; py = y + h + GAP;
        if (py + ph + 4 > r->y + r->h) py = y - GAP - ph;
        if (py < r->y + 4) {
            if (h <= STRIP * 3) { unhold(); rl_cast_close(); return 0; }
            sc.inside = 1; py = y + h - ph - 8;
        }
    }
    if (px + pw + 4 > r->x + r->w) px = r->x + r->w - pw - 4;
    if (px < r->x + 4) px = r->x + 4;
    if (py + ph + 8 > r->y + r->h && !sc.inside) py = r->y + r->h - ph - 8;
    if (py < r->y + 4) py = r->y + 4;
    sc.bar.w = (int)pw; sc.bar.h = (int)ph;
    sc.full = full; sc.px = (int)px; sc.py = (int)py;

    panel_open(&sc.frame, (int)index, "redeye-scroll-frame");
    struct wl_region *none = wl_compositor_create_region(rl_comp);
    wl_surface_set_input_region(sc.frame.surf, none);
    wl_region_destroy(none);
    int placed = 1;
    if (rl_layer_shell) {
        zwlr_layer_surface_v1_set_anchor(sc.frame.layer, 15);
        sc.frame.w = o->lw; sc.frame.h = o->lh;
        wl_surface_commit(sc.frame.surf);
    } else {
        // Only as large as the lines need, and clear of GNOME's panels, which it would be pushed away from.
        const RlRoom *q = &room[index];
        int64_t l = x - 4 > q->x ? x - 4 : q->x, t = y - 4 > q->y ? y - 4 : q->y;
        int64_t e = x + w + 4 < q->x + q->w ? x + w + 4 : q->x + q->w, b = y + h + 4 < q->y + q->h ? y + h + 4 : q->y + q->h;
        sc.fx = (int)l; sc.fy = (int)t; sc.frame.w = (int)(e - l); sc.frame.h = (int)(b - t);
        g_run++;
        if (e > l && b > t) placed = panel_window(&sc.frame, (int)index, sc.fx, sc.fy);
    }

    panel_open(&sc.bar, sc.bar_out, "redeye-scroll-panel");
    rl_input_add(sc.bar.surf, pointer, NULL, NULL, "default");
    if (rl_layer_shell) {
        zwlr_layer_surface_v1_set_size(sc.bar.layer, (uint32_t)pw, (uint32_t)ph);
        zwlr_layer_surface_v1_set_anchor(sc.bar.layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
        zwlr_layer_surface_v1_set_margin(sc.bar.layer, (int32_t)py, 0, 0, (int32_t)px);
        wl_surface_commit(sc.bar.surf);
    } else placed = placed && panel_window(&sc.bar, sc.bar_out, sc.px, sc.py);
    sc.room = room[sc.bar_out];
    sc.open = 1;
    // The picker may still be fading out (Hyprland animates layers): it must not be in the first frame.
    settle(450);
    if (!placed || !sc.bar.configured) { redeye_scroll_close(); return 0; }
    return full ? 1 : 2;
}

void redeye_scroll_size(uint32_t *w, uint32_t *h, double *scale) {
    if (sc.open) {
        g_scale = rl_output_scale(sc.bar_out);
        if (!sc.bar.view) g_scale = ceil(g_scale - 0.01);
    }
    *w = (uint32_t)lround((sc.open ? sc.bar.w : g_fixed_w) * g_scale);
    *h = (uint32_t)lround((sc.open ? sc.bar.h : g_fixed_h) * g_scale);
    *scale = g_scale;
}

// The picture got longer: the panel becomes `h` points tall, at most what its display holds, and moves
// up when it would pass the bottom. It is beside the area or on another display, so growing cannot
// cover the area. redeye_scroll_size gives the new size right after.
#define SCRIPT_ROOM 1000   // the display of a scripted run
void redeye_scroll_grow(uint32_t h) {
    if (!sc.open) {
        int to = h < SCRIPT_ROOM - 16 ? (int)h : SCRIPT_ROOM - 16;
        if (redeye_script_active() && g_fixed_full && to > g_fixed_h) g_fixed_h = to;
        return;
    }
    if (!sc.full || !sc.bar.surf || !sc.bar.configured) return;
    int64_t end_y = sc.room.y + sc.room.h, ph = (int64_t)h < sc.room.h - 16 ? (int64_t)h : sc.room.h - 16;
    if (ph <= sc.bar.h) return;
    int64_t py = sc.py;
    if (py + ph + 8 > end_y) py = end_y - ph - 8;
    if (py < sc.room.y + 4) py = sc.room.y + 4;
    if (!rl_layer_shell && py != sc.py && !panel_put(&sc.bar, sc.bar_out, sc.px, (int)py)) return;
    sc.py = (int)py;
    // The old picture stays up until the core has painted the new size.
    free(sc.pic); sc.pic = NULL; sc.pic_w = sc.pic_h = 0;
    if (!rl_layer_shell) { sc.bar.h = (int)ph; rl_plain_size(&sc.bar.plain, sc.bar.w, sc.bar.h); return; }
    sc.growing = 1;
    zwlr_layer_surface_v1_set_size(sc.bar.layer, (uint32_t)sc.bar.w, (uint32_t)ph);
    zwlr_layer_surface_v1_set_margin(sc.bar.layer, (int32_t)py, 0, 0, sc.px);
    wl_surface_commit(sc.bar.surf);
    for (uint64_t end = rl_now() + 200, now; sc.bar.h < ph && (now = rl_now()) < end;) if (rl_pump((int)(end - now)) < 0) break;
    sc.growing = 0;
}

void redeye_scroll_present(const uint8_t *px, size_t len, uint32_t w, uint32_t h) {
    if ((size_t)w * h * 4 > len || !w || !h) return;
    redeye_script_picture(px, w, h);
    if (!sc.open) return;
    if (!sc.pic || sc.pic_w != (int)w || sc.pic_h != (int)h) {
        free(sc.pic);
        sc.pic = malloc((size_t)w * h * 4);
        sc.pic_w = (int)w; sc.pic_h = (int)h;
        if (!sc.pic) return;
    }
    uint32_t *out = (uint32_t *)(void *)sc.pic;
    for (size_t i = 0, n = (size_t)w * h; i < n; i++)
        out[i] = 0xFF000000u | ((uint32_t)px[i * 4] << 16) | ((uint32_t)px[i * 4 + 1] << 8) | px[i * 4 + 2];
    panel_draw(&sc.bar);
}

void redeye_scroll_event(RedeyeInput *ev, uint32_t wait_ms) {
    if (!sc.open) { redeye_script_next(ev, g_scale); return; }
    uint64_t end = rl_now() + wait_ms;
    for (;;) {
        if (g_count) break;
        uint64_t now = rl_now();
        if (rl_pump(now < end ? (int)(end - now) : 0) < 0) { push(IN_CLOSE, 0, 0); break; }
        if (g_count || rl_now() >= end) break;
    }
    memset(ev, 0, sizeof *ev);
    if (!g_count) return;
    *ev = g_queue[g_head];
    g_head = (g_head + 1) % 64;
    g_count--;
}

// Before the last frame: a bar on the area goes away, so the strip it hid can be taken.
void redeye_scroll_hide(void) {
    if (!sc.open || !sc.inside || sc.last) return;
    panel_close(&sc.bar);
    wl_display_roundtrip(rl_dpy);
    settle(450);
    sc.last = 1;
}

void redeye_scroll_close(void) {
    if (sc.open || sc.bar.surf) { panel_close(&sc.bar); panel_close(&sc.frame); wl_display_roundtrip(rl_dpy); }
    rl_cast_close();
    unhold();
    free(sc.pic);
    memset(&sc, 0, sizeof sc);
}
