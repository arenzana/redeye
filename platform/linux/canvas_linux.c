// The canvas on Linux: a window that shows whatever picture the core paints and reports input to it.
// The mark-up editor uses it as a normal window (xdg-toplevel), the history bar as a layer-shell
// surface at the top of the display. What the input means is decided in src/markup.blood and
// src/history.blood. Also here: reading a picture from the clipboard, and starting another Redeye.
#define _GNU_SOURCE
#include <cairo.h>
#include <pango/pangocairo.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include "protocols/viewporter.h"
#include "protocols/wlr-data-control-unstable-v1.h"
#include "protocols/wlr-layer-shell-unstable-v1.h"
#include "protocols/xdg-decoration-unstable-v1.h"
#include "protocols/xdg-shell.h"
#include "../common/canvas_script.h"
#include "redeye_linux.h"

enum { CANVAS_WINDOW = 1, CANVAS_BAR = 2 };
enum { K_ESC = 1, K_ENTER = 3, K_BACK = 4, K_DEL = 5, K_LEFT = 6, K_RIGHT = 7, K_UP = 8, K_DOWN = 9 };
#define HEAD 36         // our own title bar, where the compositor draws none and asks us to
#define EDGE 6          // how close to an edge a press resizes the window (same case)
#define BTN_LEFT_ 0x110

// Under the bar, over everything else: one invisible surface per display. A press on it closes the
// bar, as with a menu, because the bar holds the keyboard and would not notice a click elsewhere.
typedef struct { struct wl_surface *surf; struct zwlr_layer_surface_v1 *layer; struct wp_viewport *view; int32_t w, h; } Catch;

static struct {
    int open, bar, configured;
    struct wl_surface *surf;
    struct xdg_surface *xs;
    struct xdg_toplevel *top;
    struct zxdg_toplevel_decoration_v1 *deco;
    struct zwlr_layer_surface_v1 *layer;
    RlPlain plain;                // the history bar where there is no layer-shell
    struct wp_viewport *view;
    struct wl_callback *frame_cb;
    int own_head;               // we draw the title bar
    int fixed;                  // still opened at a fixed size, see redeye_canvas_open
    int32_t want_w, want_h, w, h, next_w, next_h;   // points, the title bar included
    double scale;
    char title[256];
    int down, maximized;
    int close_hover;
    uint32_t press_serial;
    uint64_t head_press;
    int keyboard;               // the bar has had the keyboard
    int dragging, dropped;
    Catch catches[RL_MAX_OUTPUTS];
    int ncatch;
} cv;

static RedeyeInput g_queue[128];
static int g_head, g_count;

static void push(RedeyeInput in) {
    // Only the newest position matters, so a slow repaint never falls behind the pointer.
    if (g_count) {
        RedeyeInput *last = &g_queue[(g_head + g_count - 1) % 128];
        if (last->kind == in.kind) {
            if (in.kind == IN_MOVE || in.kind == IN_DRAG || in.kind == IN_SIZE) { *last = in; return; }
            if (in.kind == IN_WHEEL) { last->x += in.x; return; }
        }
    }
    if (g_count == 128) return;
    g_queue[(g_head + g_count++) % 128] = in;
}
static void push_kind(uint32_t kind) { push((RedeyeInput){ .kind = kind }); }

static int head_points(void) { return cv.own_head ? HEAD : 0; }
static int px(double points) { return (int)lround(points * cv.scale); }

static void typed(xkb_keysym_t sym, uint32_t mods, uint32_t ch) {
    uint32_t key = 0;
    switch (sym) {
    case XKB_KEY_Escape: key = K_ESC; break;
    case XKB_KEY_Return: case XKB_KEY_KP_Enter: key = K_ENTER; break;
    case XKB_KEY_BackSpace: key = K_BACK; break;
    case XKB_KEY_Delete: case XKB_KEY_KP_Delete: key = K_DEL; break;
    case XKB_KEY_Left: case XKB_KEY_KP_Left: key = K_LEFT; break;
    case XKB_KEY_Right: case XKB_KEY_KP_Right: key = K_RIGHT; break;
    case XKB_KEY_Up: case XKB_KEY_KP_Up: key = K_UP; break;
    case XKB_KEY_Down: case XKB_KEY_KP_Down: key = K_DOWN; break;
    }
    if (key) push((RedeyeInput){ .kind = IN_KEY, .key = key, .mods = mods });
    else if (sym && (mods & RL_CTRL)) push((RedeyeInput){ .kind = IN_KEY, .mods = mods, .ch = ch });
    else if (ch >= 32 && ch != 127) push((RedeyeInput){ .kind = IN_TEXT, .ch = ch });
}
static void focus(int on) {
    if (on) cv.keyboard = 1;
    else if (cv.bar && cv.keyboard && !cv.dragging) push_kind(IN_CLOSE);
}

// Which edges a point is on, as xdg_toplevel_resize wants them (0: none).
static uint32_t edges_at(double x, double y) {
    if (!cv.own_head || cv.maximized) return 0;
    uint32_t e = 0;
    if (y < EDGE) e |= XDG_TOPLEVEL_RESIZE_EDGE_TOP; else if (y > cv.h - EDGE) e |= XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM;
    if (x < EDGE) e |= XDG_TOPLEVEL_RESIZE_EDGE_LEFT; else if (x > cv.w - EDGE) e |= XDG_TOPLEVEL_RESIZE_EDGE_RIGHT;
    return e;
}
static const char *edge_cursor(uint32_t e) {
    switch (e) {
    case XDG_TOPLEVEL_RESIZE_EDGE_TOP: case XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM: return "ns-resize";
    case XDG_TOPLEVEL_RESIZE_EDGE_LEFT: case XDG_TOPLEVEL_RESIZE_EDGE_RIGHT: return "ew-resize";
    case XDG_TOPLEVEL_RESIZE_EDGE_TOP_LEFT: case XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM_RIGHT: return "nwse-resize";
    default: return "nesw-resize";
    }
}

static void pointer(void *ud, int kind, double x, double y, uint32_t button, uint32_t serial) {
    (void)ud;
    if (kind == RL_WHEEL) {
        // A mouse wheel only turns one way; let it move the bar sideways too.
        double d = fabs(x) > fabs(y) ? x : y;
        if (d != 0) push((RedeyeInput){ .kind = IN_WHEEL, .x = d * cv.scale });
        return;
    }
    if (kind == RL_LEAVE) return;
    double cy = y - head_points();
    if (!cv.down && cv.own_head) {
        uint32_t e = edges_at(x, y);
        int over_close = y < HEAD && x >= cv.w - HEAD;
        if (over_close != cv.close_hover) { cv.close_hover = over_close; push_kind(IN_SIZE); }
        if (e || cy < 0) {
            rl_cursor(cv.surf, e ? edge_cursor(e) : "default");
            if (kind != RL_DOWN || button != BTN_LEFT_) return;
            if (e) xdg_toplevel_resize(cv.top, rl_seat, serial, e);
            else if (over_close) push_kind(IN_CLOSE);
            else if (rl_now() - cv.head_press < 400) {
                if (cv.maximized) xdg_toplevel_unset_maximized(cv.top); else xdg_toplevel_set_maximized(cv.top);
            } else { cv.head_press = rl_now(); xdg_toplevel_move(cv.top, rl_seat, serial); }
            return;
        }
    }
    RedeyeInput in = { .kind = IN_MOVE, .x = x * cv.scale, .y = cy * cv.scale };
    if (kind == RL_DOWN || kind == RL_UP) {
        if (button != BTN_LEFT_) return;
        if (kind == RL_DOWN) { cv.down = 1; cv.press_serial = serial; in.kind = IN_DOWN; }
        else { if (!cv.down) return; cv.down = 0; in.kind = IN_UP; }
    } else if (cv.down) in.kind = IN_DRAG;
    push(in);
}

// ---------------------------------------------------------------------------------------------
// The surface

static void set_scale(double s) {
    // Without a viewport the buffer can only be a whole multiple of the surface.
    if (!rl_viewporter) s = ceil(s - 0.01);
    if (s < 0.5 || s > 8 || fabs(s - cv.scale) < 0.001) return;
    cv.scale = s;
    push_kind(IN_SIZE);
}
static void surf_enter(void *d, struct wl_surface *s, struct wl_output *o) {
    (void)d; (void)s;
    for (int i = 0; i < rl_nout; i++) if (rl_out[i].out == o) set_scale(rl_output_scale(i));
}
static void surf_leave(void *d, struct wl_surface *s, struct wl_output *o) { (void)d; (void)s; (void)o; }
static void surf_scale(void *d, struct wl_surface *s, int32_t f) { (void)d; (void)s; (void)f; }
static void surf_transform(void *d, struct wl_surface *s, uint32_t t) { (void)d; (void)s; (void)t; }
static const struct wl_surface_listener surf_listener = { surf_enter, surf_leave, surf_scale, surf_transform };

static void sized(int32_t w, int32_t h) {
    if (w <= 0) w = cv.w > 0 ? cv.w : cv.want_w;
    if (h <= 0) h = cv.h > 0 ? cv.h : cv.want_h;
    if (w != cv.w || h != cv.h || !cv.configured) { cv.w = w; cv.h = h; push_kind(IN_SIZE); }
    cv.configured = 1;
}
static void xs_configure(void *d, struct xdg_surface *xs, uint32_t serial) {
    (void)d;
    xdg_surface_ack_configure(xs, serial);
    sized(cv.next_w, cv.next_h);
}
static const struct xdg_surface_listener xs_listener = { xs_configure };
static void top_configure(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *states) {
    (void)d; (void)t;
    cv.next_w = w; cv.next_h = h; cv.maximized = 0;
    uint32_t *s;
    wl_array_for_each(s, states) if (*s == XDG_TOPLEVEL_STATE_MAXIMIZED || *s == XDG_TOPLEVEL_STATE_FULLSCREEN) cv.maximized = 1;
}
static void top_close(void *d, struct xdg_toplevel *t) { (void)d; (void)t; push_kind(IN_CLOSE); }
static void top_bounds(void *d, struct xdg_toplevel *t, int32_t w, int32_t h) { (void)d; (void)t; (void)w; (void)h; }
static void top_caps(void *d, struct xdg_toplevel *t, struct wl_array *caps) { (void)d; (void)t; (void)caps; }
static const struct xdg_toplevel_listener top_listener = { top_configure, top_close, top_bounds, top_caps };
static void deco_mode(void *d, struct zxdg_toplevel_decoration_v1 *x, uint32_t mode) {
    (void)d; (void)x;
    int own = mode == ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE;
    if (own != cv.own_head) { cv.own_head = own; push_kind(IN_SIZE); }
}
static const struct zxdg_toplevel_decoration_v1_listener deco_listener = { deco_mode };

static void layer_configure(void *d, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h) {
    (void)d;
    zwlr_layer_surface_v1_ack_configure(l, serial);
    sized((int32_t)w, (int32_t)h);
}
static void layer_closed(void *d, struct zwlr_layer_surface_v1 *l) { (void)d; (void)l; push_kind(IN_CLOSE); }
static void plain_sized(RlPlain *p, int w, int h) { (void)p; sized(w, h); }
static void plain_closed(RlPlain *p) { (void)p; push_kind(IN_CLOSE); }
static const struct zwlr_layer_surface_v1_listener layer_listener = { layer_configure, layer_closed };

static void frame_done(void *d, struct wl_callback *cb, uint32_t t) {
    (void)d; (void)t;
    wl_callback_destroy(cb);
    cv.frame_cb = NULL;
}
static const struct wl_callback_listener frame_listener = { frame_done };

static void catch_pointer(void *ud, int kind, double x, double y, uint32_t button, uint32_t serial) {
    (void)ud; (void)x; (void)y; (void)button; (void)serial;
    if (kind == RL_DOWN && !cv.dragging) push_kind(IN_CLOSE);
}
static void catch_configure(void *d, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h) {
    Catch *c = d;
    zwlr_layer_surface_v1_ack_configure(l, serial);
    c->w = (int32_t)w; c->h = (int32_t)h;
    cairo_surface_t *cs = NULL;
    struct wl_buffer *b = rl_buffer(1, 1, &cs);   // starts out fully transparent
    if (!b) return;
    cairo_surface_destroy(cs);
    wp_viewport_set_destination(c->view, c->w > 0 ? c->w : 1, c->h > 0 ? c->h : 1);
    wl_surface_attach(c->surf, b, 0, 0);
    wl_surface_damage(c->surf, 0, 0, c->w, c->h);
    wl_surface_commit(c->surf);
}
static void catch_closed(void *d, struct zwlr_layer_surface_v1 *l) { (void)d; (void)l; }
static const struct zwlr_layer_surface_v1_listener catch_listener = { catch_configure, catch_closed };
static void catches_open(void) {
    if (!rl_viewporter || !rl_layer_shell) return;
    for (int i = 0; i < rl_nout; i++) {
        Catch *c = &cv.catches[cv.ncatch++];
        c->surf = wl_compositor_create_surface(rl_comp);
        c->view = wp_viewporter_get_viewport(rl_viewporter, c->surf);
        c->layer = zwlr_layer_shell_v1_get_layer_surface(rl_layer_shell, c->surf, rl_out[i].out, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "redeye-outside");
        zwlr_layer_surface_v1_add_listener(c->layer, &catch_listener, c);
        zwlr_layer_surface_v1_set_anchor(c->layer, 15);
        zwlr_layer_surface_v1_set_exclusive_zone(c->layer, -1);
        zwlr_layer_surface_v1_set_keyboard_interactivity(c->layer, 0);
        rl_input_add(c->surf, catch_pointer, NULL, NULL, "default");
        wl_surface_commit(c->surf);
    }
    wl_display_roundtrip(rl_dpy);
    wl_display_roundtrip(rl_dpy);
}
// While a shot is dragged out, the displays have to be reachable under these surfaces.
static void catches_pass(int pass) {
    for (int i = 0; i < cv.ncatch; i++) {
        struct wl_region *r = pass ? wl_compositor_create_region(rl_comp) : NULL;
        wl_surface_set_input_region(cv.catches[i].surf, r);
        wl_surface_commit(cv.catches[i].surf);
        if (r) wl_region_destroy(r);
    }
}

void redeye_canvas_close(void);

// Opens the window. `w` and `h` are points; a bar is as wide as the display. 0 ok, 1 there is no
// Wayland session, 2 the compositor cannot show this kind of window.
int32_t redeye_canvas_open(uint32_t kind, const uint8_t *title, size_t n, uint32_t w, uint32_t h) {
    memset(&cv, 0, sizeof cv);
    g_head = g_count = 0;
    cv.bar = kind == CANVAS_BAR;
    cv.scale = 2;
    if (redeye_script_active()) { cv.w = w ? (int32_t)w : 1280; cv.h = (int32_t)h; return 0; }
    if (rl_ensure() != 0) return 1;
    if (!rl_wm_base && !(cv.bar && rl_layer_shell)) return 2;
    snprintf(cv.title, sizeof cv.title, "%.*s", (int)n, (const char *)title);
    int at = rl_pointer_output();
    RlOutput *o = &rl_out[at < 0 ? 0 : at];
    cv.scale = 1;
    set_scale(rl_output_scale(at < 0 ? 0 : at));
    g_count = 0;
    cv.want_w = (int32_t)w; cv.want_h = (int32_t)h;

    if (cv.bar) catches_open();
    cv.surf = wl_compositor_create_surface(rl_comp);
    wl_surface_add_listener(cv.surf, &surf_listener, NULL);
    if (rl_viewporter) cv.view = wp_viewporter_get_viewport(rl_viewporter, cv.surf);
    rl_input_add(cv.surf, pointer, NULL, NULL, "default");
    rl_input_typing(cv.surf, typed, focus);
    cv.open = 1;
    if (cv.bar && !rl_layer_shell) {
        // A window as wide as fits; the desktop puts it where it puts windows.
        cv.want_w = o->lw - 40;
        rl_plain_open(&cv.plain, cv.surf, cv.title, cv.want_w, cv.want_h, NULL, 0, plain_sized, plain_closed);
    } else if (cv.bar) {
        cv.want_w = o->lw;
        // When the compositor does not say where the pointer is, it picks the display in use.
        cv.layer = zwlr_layer_shell_v1_get_layer_surface(rl_layer_shell, cv.surf, at < 0 ? NULL : o->out, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "redeye-history");
        zwlr_layer_surface_v1_add_listener(cv.layer, &layer_listener, NULL);
        zwlr_layer_surface_v1_set_size(cv.layer, 0, h);
        zwlr_layer_surface_v1_set_anchor(cv.layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
        zwlr_layer_surface_v1_set_keyboard_interactivity(cv.layer, 1);   // exclusive, until it closes
    } else {
        if (o->lw > 0 && cv.want_w > o->lw - 40) cv.want_w = o->lw - 40;
        if (o->lh > 0 && cv.want_h > o->lh - 80) cv.want_h = o->lh - 80;
        cv.xs = xdg_wm_base_get_xdg_surface(rl_wm_base, cv.surf);
        xdg_surface_add_listener(cv.xs, &xs_listener, NULL);
        cv.top = xdg_surface_get_toplevel(cv.xs);
        xdg_toplevel_add_listener(cv.top, &top_listener, NULL);
        xdg_toplevel_set_title(cv.top, cv.title);
        xdg_toplevel_set_app_id(cv.top, "org.arenzana.redeye");
        if (rl_decoration) {
            cv.deco = zxdg_decoration_manager_v1_get_toplevel_decoration(rl_decoration, cv.top);
            zxdg_toplevel_decoration_v1_add_listener(cv.deco, &deco_listener, NULL);
            zxdg_toplevel_decoration_v1_set_mode(cv.deco, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
        } else { cv.own_head = 1; cv.want_h += HEAD; }
        // Tiling compositors float a window that opens at a fixed size. The limits come off once it
        // is on screen, so it can still be resized.
        cv.fixed = 1;
        xdg_toplevel_set_min_size(cv.top, cv.want_w, cv.want_h);
        xdg_toplevel_set_max_size(cv.top, cv.want_w, cv.want_h);
    }
    if (!cv.plain.top) wl_surface_commit(cv.surf);   // without a buffer this asks for a size
    uint64_t end = rl_now() + 5000;
    while (!cv.configured && rl_now() < end) if (rl_pump(50) < 0) break;
    if (!cv.configured) { redeye_canvas_close(); return 2; }
    g_count = 0;                  // the core asks for the size first thing
    return 0;
}

// The picture the window needs, in pixels, and the pixels per point.
void redeye_canvas_size(uint32_t *w, uint32_t *h, double *scale) {
    *w = (uint32_t)px(cv.w);
    int ph = px(cv.h) - px(head_points());
    *h = (uint32_t)(ph > 1 ? ph : 1);
    *scale = cv.scale;
}

void redeye_canvas_event(RedeyeInput *ev, uint32_t wait_ms) {
    if (!cv.open) { redeye_script_next(ev, cv.scale); return; }
    uint64_t end = rl_now() + wait_ms;
    wl_display_dispatch_pending(rl_dpy);
    for (;;) {
        int next = rl_key_repeat();
        if (g_count) break;
        uint64_t now = rl_now();
        if (now >= end) break;
        int wait = (int)(end - now);
        if (next >= 0 && next < wait) wait = next;
        if (rl_pump(wait) < 0) { push_kind(IN_CLOSE); break; }   // the compositor is gone
    }
    // Take in whatever else is waiting, so a burst of movement is one repaint.
    if (g_count) rl_pump(0);
    memset(ev, 0, sizeof *ev);
    if (!g_count) return;
    *ev = g_queue[g_head];
    g_head = (g_head + 1) % 128;
    g_count--;
}

static void draw_head(cairo_t *cr) {
    cairo_scale(cr, cv.scale, cv.scale);
    cairo_set_source_rgb(cr, 0x17 / 255.0, 0x19 / 255.0, 0x1C / 255.0);
    cairo_rectangle(cr, 0, 0, cv.w, HEAD);
    cairo_fill(cr);
    rl_text(cr, cv.title, (cv.w - rl_text_width(cv.title, 13, 1)) / 2, 10, 13, 1, 0xE6E8EC);
    double x = cv.w - HEAD / 2.0, y = HEAD / 2.0;
    if (cv.close_hover) {
        cairo_arc(cr, x, y, 12, 0, 2 * M_PI);
        cairo_set_source_rgb(cr, 0x2A / 255.0, 0x2D / 255.0, 0x33 / 255.0);
        cairo_fill(cr);
    }
    cairo_set_source_rgb(cr, 0.9, 0.91, 0.925);
    cairo_set_line_width(cr, 1.5);
    cairo_move_to(cr, x - 4.5, y - 4.5); cairo_line_to(cr, x + 4.5, y + 4.5);
    cairo_move_to(cr, x + 4.5, y - 4.5); cairo_line_to(cr, x - 4.5, y + 4.5);
    cairo_stroke(cr);
}

void redeye_canvas_present(const uint8_t *rgba, size_t len, uint32_t w, uint32_t h) {
    if ((size_t)w * h * 4 > len || !w || !h) return;
    redeye_script_picture(rgba, w, h);
    if (!cv.open) return;
    // Not faster than the display shows them; a hidden window gets no answer, so do not insist.
    for (uint64_t end = rl_now() + 40; cv.frame_cb && rl_now() < end;) if (rl_pump(10) < 0) return;
    int hp = px(head_points());
    cairo_surface_t *cs = NULL;
    struct wl_buffer *b = rl_buffer((int)w, (int)h + hp, &cs);
    if (!b) return;
    if (hp) { cairo_t *cr = cairo_create(cs); draw_head(cr); cairo_destroy(cr); }
    cairo_surface_flush(cs);
    uint32_t *out = (uint32_t *)(void *)cairo_image_surface_get_data(cs) + (size_t)hp * w;
    for (size_t i = 0, n = (size_t)w * h; i < n; i++)
        out[i] = 0xFF000000u | ((uint32_t)rgba[i * 4] << 16) | ((uint32_t)rgba[i * 4 + 1] << 8) | rgba[i * 4 + 2];
    cairo_surface_mark_dirty(cs);
    cairo_surface_destroy(cs);
    if (cv.view) wp_viewport_set_destination(cv.view, cv.w, cv.h);
    else wl_surface_set_buffer_scale(cv.surf, (int32_t)cv.scale);
    if (cv.xs) xdg_surface_set_window_geometry(cv.xs, 0, 0, cv.w, cv.h);
    wl_surface_attach(cv.surf, b, 0, 0);
    wl_surface_damage_buffer(cv.surf, 0, 0, (int32_t)w, (int32_t)h + hp);
    if (!cv.frame_cb) {
        cv.frame_cb = wl_surface_frame(cv.surf);
        wl_callback_add_listener(cv.frame_cb, &frame_listener, NULL);
    }
    wl_surface_commit(cv.surf);
    if (cv.fixed) {
        cv.fixed = 0;
        wl_display_roundtrip(rl_dpy);
        xdg_toplevel_set_min_size(cv.top, cv.want_w < 900 ? cv.want_w : 900, cv.want_h < 420 ? cv.want_h : 420);
        xdg_toplevel_set_max_size(cv.top, 0, 0);
        wl_surface_commit(cv.surf);
    }
    wl_display_flush(rl_dpy);
}

// Draws one line of text into an 8-bit coverage mask. 0 ok, 1 it does not fit.
int32_t redeye_canvas_text(const uint8_t *text, size_t n, double size, uint32_t face,
                           uint8_t *mask, size_t cap, uint32_t *w, uint32_t *h) {
    static cairo_surface_t *probe;
    static cairo_t *pcr;
    if (!probe) { probe = cairo_image_surface_create(CAIRO_FORMAT_A8, 1, 1); pcr = cairo_create(probe); }
    PangoLayout *lay = pango_cairo_create_layout(pcr);
    rl_language(lay);
    PangoFontDescription *fd = pango_font_description_new();
    pango_font_description_set_family(fd, face == 2 ? "JetBrains Mono, JetBrainsMono Nerd Font, monospace" : "Inter, sans-serif");
    pango_font_description_set_absolute_size(fd, size * PANGO_SCALE);
    pango_font_description_set_weight(fd, face == 1 ? PANGO_WEIGHT_SEMIBOLD : PANGO_WEIGHT_NORMAL);
    pango_layout_set_font_description(lay, fd);
    pango_layout_set_single_paragraph_mode(lay, TRUE);
    pango_layout_set_text(lay, (const char *)text, (int)n);
    int tw = 0, th = 0;
    pango_layout_get_pixel_size(lay, &tw, &th);
    tw += 2;
    int32_t rc = 1;
    if (th > 0 && (size_t)tw * (size_t)th <= cap) {
        cairo_surface_t *cs = cairo_image_surface_create(CAIRO_FORMAT_A8, tw, th);
        cairo_t *cr = cairo_create(cs);
        cairo_move_to(cr, 1, 0);
        pango_cairo_show_layout(cr, lay);
        cairo_destroy(cr);
        cairo_surface_flush(cs);
        const uint8_t *p = cairo_image_surface_get_data(cs);
        int stride = cairo_image_surface_get_stride(cs);
        for (int y = 0; p && y < th; y++) memcpy(mask + (size_t)y * (size_t)tw, p + (size_t)y * (size_t)stride, (size_t)tw);
        if (p) { *w = (uint32_t)tw; *h = (uint32_t)th; rc = 0; }
        cairo_surface_destroy(cs);
    }
    pango_font_description_free(fd);
    g_object_unref(lay);
    return rc;
}

void redeye_canvas_cursor(uint32_t shape) {
    if (cv.open) rl_cursor(cv.surf, shape == 1 ? "crosshair" : shape == 2 ? "text" : shape == 3 ? "pointer" : "default");
}

int32_t redeye_canvas_main_key(void) { return 0; }

void redeye_canvas_close(void) {
    if (!cv.open) return;
    cv.open = 0;
    rl_input_remove(cv.surf);
    if (cv.frame_cb) wl_callback_destroy(cv.frame_cb);
    if (cv.view) wp_viewport_destroy(cv.view);
    if (cv.deco) zxdg_toplevel_decoration_v1_destroy(cv.deco);
    if (cv.top) xdg_toplevel_destroy(cv.top);
    if (cv.xs) xdg_surface_destroy(cv.xs);
    if (cv.layer) zwlr_layer_surface_v1_destroy(cv.layer);
    rl_plain_close(&cv.plain);
    wl_surface_destroy(cv.surf);
    for (int i = 0; i < cv.ncatch; i++) {
        rl_input_remove(cv.catches[i].surf);
        wp_viewport_destroy(cv.catches[i].view);
        zwlr_layer_surface_v1_destroy(cv.catches[i].layer);
        wl_surface_destroy(cv.catches[i].surf);
    }
    memset(&cv, 0, sizeof cv);
    g_count = 0;
    wl_display_roundtrip(rl_dpy);
}

// ---------------------------------------------------------------------------------------------
// Files, whole

static uint8_t *read_fd(int fd, size_t *len, uint64_t end) {
    size_t cap = 1 << 16, at = 0;
    uint8_t *buf = malloc(cap);
    int ok = 0;
    while (buf && at < ((size_t)256 << 20)) {
        struct pollfd p = { fd, POLLIN, 0 };
        uint64_t now = rl_now();
        if (now >= end) break;
        int r = poll(&p, 1, (int)(end - now));
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        if (at == cap) {
            uint8_t *more = realloc(buf, cap * 2);
            if (!more) break;
            buf = more; cap *= 2;
        }
        ssize_t n = read(fd, buf + at, cap - at);
        if (n < 0) { if (errno == EINTR || errno == EAGAIN) continue; break; }
        if (n == 0) { ok = 1; break; }
        at += (size_t)n;
    }
    if (!ok || at == 0) { free(buf); return NULL; }
    *len = at;
    return buf;
}
static uint8_t *read_path(const char *path, size_t *len) {
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return NULL;
    struct stat st;
    uint8_t *b = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) ? read_fd(fd, len, rl_now() + 5000) : NULL;
    close(fd);
    return b;
}

// ---------------------------------------------------------------------------------------------
// Dragging a shot out as a file

static struct { char path[4096]; uint8_t *png; size_t len; } dg;

static void src_target(void *d, struct wl_data_source *s, const char *mime) { (void)d; (void)s; (void)mime; }
static void src_send(void *d, struct wl_data_source *s, const char *mime, int32_t fd) {
    (void)d; (void)s;
    if (!strcmp(mime, "image/png")) rl_send_all(fd, dg.png, dg.len);
    else {
        char uri[3 * sizeof dg.path];
        rl_uri(dg.path, uri, sizeof uri - 3);
        if (!strcmp(mime, "text/uri-list")) strcat(uri, "\r\n");
        rl_send_all(fd, uri, strlen(uri));
    }
    close(fd);
}
static void src_cancelled(void *d, struct wl_data_source *s) { (void)d; (void)s; cv.dragging = 0; }
static void src_drop(void *d, struct wl_data_source *s) { (void)d; (void)s; }
static void src_finished(void *d, struct wl_data_source *s) { (void)d; (void)s; cv.dropped = 1; cv.dragging = 0; }
static void src_action(void *d, struct wl_data_source *s, uint32_t a) { (void)d; (void)s; (void)a; }
static const struct wl_data_source_listener src_listener = { src_target, src_send, src_cancelled, src_drop, src_finished, src_action };

// Redeye takes no drops: offers are kept only so that they can be released.
static struct wl_data_offer *g_offer;
static void drop_offer(void) { if (g_offer) wl_data_offer_destroy(g_offer); g_offer = NULL; }
static void dev_offer(void *d, struct wl_data_device *v, struct wl_data_offer *o) { (void)d; (void)v; drop_offer(); g_offer = o; }
static void dev_enter(void *d, struct wl_data_device *v, uint32_t n, struct wl_surface *s, wl_fixed_t x, wl_fixed_t y, struct wl_data_offer *o) {
    (void)d; (void)v; (void)n; (void)s; (void)x; (void)y; (void)o;
}
static void dev_leave(void *d, struct wl_data_device *v) { (void)d; (void)v; drop_offer(); }
static void dev_motion(void *d, struct wl_data_device *v, uint32_t t, wl_fixed_t x, wl_fixed_t y) { (void)d; (void)v; (void)t; (void)x; (void)y; }
static void dev_drop(void *d, struct wl_data_device *v) { (void)d; (void)v; }
static void dev_selection(void *d, struct wl_data_device *v, struct wl_data_offer *o) { (void)d; (void)v; if (o && o == g_offer) drop_offer(); }
static const struct wl_data_device_listener dev_listener = { dev_offer, dev_enter, dev_leave, dev_motion, dev_drop, dev_selection };

// Drags a file out of the window. Returns when the drag is over: 1 dropped somewhere, 0 not.
int32_t redeye_canvas_drag(const uint8_t *path, size_t n) {
    if (!cv.open || !rl_data_mgr || !rl_seat || n == 0 || n >= sizeof dg.path) return 0;
    memcpy(dg.path, path, n); dg.path[n] = 0;
    free(dg.png);
    dg.png = read_path(dg.path, &dg.len);
    if (!dg.png) return 0;
    signal(SIGPIPE, SIG_IGN);
    struct wl_data_device *dev = wl_data_device_manager_get_data_device(rl_data_mgr, rl_seat);
    wl_data_device_add_listener(dev, &dev_listener, NULL);
    struct wl_data_source *src = wl_data_device_manager_create_data_source(rl_data_mgr);
    wl_data_source_add_listener(src, &src_listener, NULL);
    wl_data_source_offer(src, "text/uri-list");
    wl_data_source_offer(src, "image/png");
    if (wl_data_device_manager_get_version(rl_data_mgr) >= 3) wl_data_source_set_actions(src, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
    struct wl_surface *icon = wl_compositor_create_surface(rl_comp);
    cv.dragging = 1; cv.dropped = 0;
    catches_pass(1);
    wl_data_device_start_drag(dev, src, cv.surf, icon, cv.press_serial);
    // What follows the pointer: the shot, small.
    cairo_surface_t *im = cairo_image_surface_create_from_png(dg.path);
    if (cairo_surface_status(im) == CAIRO_STATUS_SUCCESS) {
        double iw = cairo_image_surface_get_width(im), ih = cairo_image_surface_get_height(im);
        double k = fmin(fmin(200 / iw, 120 / ih), 1);
        int s = (int)ceil(cv.scale - 0.01), w = (int)ceil(iw * k), h = (int)ceil(ih * k);
        cairo_surface_t *cs = NULL;
        struct wl_buffer *b = rl_buffer(w * s, h * s, &cs);
        if (b) {
            cairo_t *cr = cairo_create(cs);
            cairo_scale(cr, s * k, s * k);
            cairo_set_source_surface(cr, im, 0, 0);
            cairo_paint_with_alpha(cr, 0.9);
            cairo_destroy(cr);
            cairo_surface_flush(cs); cairo_surface_destroy(cs);
            wl_surface_set_buffer_scale(icon, s);
            wl_surface_attach(icon, b, 0, 0);
            wl_surface_damage_buffer(icon, 0, 0, w * s, h * s);
            wl_surface_commit(icon);
        }
    }
    cairo_surface_destroy(im);
    while (cv.dragging) if (rl_pump(250) < 0) break;
    int dropped = cv.dropped;
    wl_data_source_destroy(src);
    wl_surface_destroy(icon);
    drop_offer();
    if (wl_data_device_get_version(dev) >= 2) wl_data_device_release(dev); else wl_data_device_destroy(dev);
    cv.dragging = 0; cv.down = 0;
    catches_pass(0);
    wl_display_flush(rl_dpy);
    g_count = 0;
    return dropped;
}

// ---------------------------------------------------------------------------------------------
// The clipboard's picture, over a connection of its own (data-control needs no focused window)

static const char *const PICTURES[] = { "image/png", "image/jpeg", "image/webp", "image/bmp", "text/uri-list" };
enum { NPICT = 5 };
typedef struct { struct zwlr_data_control_offer_v1 *id; unsigned has; } Offer;
typedef struct { struct zwlr_data_control_manager_v1 *mgr; struct wl_seat *seat; Offer seen[8]; int n; Offer *now; } Paste;

static void po_offer(void *d, struct zwlr_data_control_offer_v1 *o, const char *mime) {
    Paste *p = d;
    for (int i = 0; i < p->n; i++)
        if (p->seen[i].id == o) for (int k = 0; k < NPICT; k++) if (!strcmp(mime, PICTURES[k])) p->seen[i].has |= 1u << k;
}
static const struct zwlr_data_control_offer_v1_listener po_listener = { po_offer };
static void pd_offer(void *d, struct zwlr_data_control_device_v1 *v, struct zwlr_data_control_offer_v1 *o) {
    (void)v;
    Paste *p = d;
    if (p->n == 8) return;
    p->seen[p->n++] = (Offer){ o, 0 };
    zwlr_data_control_offer_v1_add_listener(o, &po_listener, p);
}
static void pd_selection(void *d, struct zwlr_data_control_device_v1 *v, struct zwlr_data_control_offer_v1 *o) {
    (void)v;
    Paste *p = d;
    p->now = NULL;
    for (int i = 0; i < p->n; i++) if (o && p->seen[i].id == o) p->now = &p->seen[i];
}
static void pd_finished(void *d, struct zwlr_data_control_device_v1 *v) { (void)d; (void)v; }
static void pd_primary(void *d, struct zwlr_data_control_device_v1 *v, struct zwlr_data_control_offer_v1 *o) { (void)d; (void)v; (void)o; }
static const struct zwlr_data_control_device_v1_listener pd_listener = { pd_offer, pd_selection, pd_finished, pd_primary };
static void pr_global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t ver) {
    Paste *p = d;
    if (!strcmp(iface, zwlr_data_control_manager_v1_interface.name)) p->mgr = wl_registry_bind(r, name, &zwlr_data_control_manager_v1_interface, ver < 2 ? ver : 2);
    else if (!strcmp(iface, "ext_data_control_manager_v1") && !p->mgr) p->mgr = rl_ext_control(r, name);
    else if (!strcmp(iface, wl_seat_interface.name) && !p->seat) p->seat = wl_registry_bind(r, name, &wl_seat_interface, 1);
}
static void pr_remove(void *d, struct wl_registry *r, uint32_t name) { (void)d; (void)r; (void)name; }
static const struct wl_registry_listener pr_listener = { pr_global, pr_remove };

// The first local file in a text/uri-list, as a path. 0 when there is one.
static int first_file(const char *list, size_t n, char *out, size_t cap) {
    for (size_t i = 0; i < n;) {
        size_t e = i;
        while (e < n && list[e] != '\n' && list[e] != '\r') e++;
        if (e - i > 7 && !strncmp(list + i, "file://", 7)) {
            i += 7;
            while (i < e && list[i] != '/') i++;   // a host name
            size_t at = 0;
            for (; i < e && at + 1 < cap; i++) {
                unsigned v;
                char hex[3] = { 0 };
                if (list[i] == '%' && i + 2 < e) { hex[0] = list[i + 1]; hex[1] = list[i + 2]; }
                if (hex[0] && sscanf(hex, "%2x", &v) == 1) { out[at++] = (char)v; i += 2; }
                else out[at++] = list[i];
            }
            out[at] = 0;
            return at ? 0 : 1;
        }
        i = e + 1;
    }
    return 1;
}

// What came through the pipe for PICTURES[k]: the picture, or the file the list names.
static uint8_t *taken(int fd, int k, size_t *len) {
    uint8_t *got = read_fd(fd, len, rl_now() + 5000);
    if (!got || k != NPICT - 1) return got;
    char path[4096];
    int have = first_file((const char *)got, *len, path, sizeof path) == 0;
    free(got);
    return have ? read_path(path, len) : NULL;
}
// Never waits more than a few seconds, whatever the app that owns the clipboard does.
static uint8_t *paste(size_t *len) {
    struct wl_display *dpy = wl_display_connect(NULL);
    if (!dpy) return NULL;
    Paste p = { 0 };
    uint8_t *got = NULL;
    struct wl_registry *reg = wl_display_get_registry(dpy);
    wl_registry_add_listener(reg, &pr_listener, &p);
    wl_display_roundtrip(dpy);
    int control = p.mgr && p.seat;
    if (control) {
        struct zwlr_data_control_device_v1 *dev = zwlr_data_control_manager_v1_get_data_device(p.mgr, p.seat);
        zwlr_data_control_device_v1_add_listener(dev, &pd_listener, &p);
        wl_display_roundtrip(dpy);
        wl_display_roundtrip(dpy);
        for (int k = 0; p.now && k < NPICT && !got; k++) {
            int fd[2];
            if (!(p.now->has & (1u << k)) || pipe2(fd, O_CLOEXEC) != 0) continue;
            zwlr_data_control_offer_v1_receive(p.now->id, PICTURES[k], fd[1]);
            wl_display_flush(dpy);
            close(fd[1]);
            got = taken(fd[0], k, len);
            close(fd[0]);
        }
    }
    wl_display_disconnect(dpy);
    // GNOME: only a focused window may read the clipboard.
    RlFocus *f = control ? NULL : rl_focus_open();
    for (int k = 0; f && k < NPICT && !got; k++) {
        int fd[2];
        if (pipe2(fd, O_CLOEXEC) != 0) break;
        int has = rl_focus_receive(f, PICTURES[k], fd[1]);
        close(fd[1]);
        if (has) got = taken(fd[0], k, len);
        close(fd[0]);
    }
    rl_focus_close(f);
    return got;
}

// Copies `d` when it fits; always returns its length.
static int64_t give(const uint8_t *d, size_t n, uint8_t *out, size_t cap) {
    if (d && n && n <= cap) memcpy(out, d, n);
    return d ? (int64_t)n : 0;
}
// The core asks twice, for the length and then for the bytes: both times the same picture.
int64_t redeye_paste_png(uint8_t *out, size_t cap) {
    static uint8_t *kept;
    static size_t n;
    if (!kept) kept = paste(&n);
    int64_t r = give(kept, n, out, cap);
    if (kept && n <= cap) { free(kept); kept = NULL; }
    return r;
}
int64_t redeye_thumb_png(uint8_t *out, size_t cap) {
    size_t n = 0;
    const uint8_t *p = rl_thumb_png(&n);
    return give(p, n, out, cap);
}

int64_t redeye_translate(const uint8_t *text, size_t n, uint8_t *out, size_t cap) {
    char buf[1024];
    if (n >= sizeof buf) return 0;
    memcpy(buf, text, n); buf[n] = 0;
    const char *t = redeye_tr(buf);
    size_t len = strlen(t);
    if (len > cap) return 0;
    memcpy(out, t, len);
    return (int64_t)len;
}

// Starts another copy of this program. The arguments are separated by newlines. 0 when it started.
// The copy outlives this one, and is nobody's zombie.
int32_t redeye_spawn(const uint8_t *args, size_t n) {
    char buf[8192];
    char *argv[16] = { "redeye" };
    int argc = 1;
    if (n == 0 || n >= sizeof buf) return 1;
    memcpy(buf, args, n); buf[n] = 0;
    for (char *save = NULL, *t = strtok_r(buf, "\n", &save); t && argc < 15; t = strtok_r(NULL, "\n", &save)) argv[argc++] = t;
    // By its path when it still has one, so that process lists show "redeye" and not "exe".
    char self[4096];
    ssize_t sn = readlink("/proc/self/exe", self, sizeof self - 1);
    self[sn > 0 ? sn : 0] = 0;
    // The previews would be in the pictures of a scrolling capture: away until it ends.
    int scroll = argc > 1 && !strcmp(argv[1], "scroll");
    int told[2];
    if (pipe2(told, O_CLOEXEC) != 0) return 1;
    if (scroll) rl_thumb_scroll(1);
    pid_t pid = fork();
    if (pid < 0) { close(told[0]); close(told[1]); if (scroll) rl_thumb_scroll(0); return 1; }
    if (pid == 0) {
        if (!scroll && fork() != 0) _exit(0);   // a scrolling capture stays a child: how it ends is waited for
        setsid();
        int nul = open("/dev/null", O_RDWR);
        if (nul >= 0) { dup2(nul, 0); dup2(nul, 1); if (!rl_debug()) dup2(nul, 2); }
        for (int fd = 3; fd < 256; fd++) if (fd != told[1]) close(fd);
        signal(SIGPIPE, SIG_DFL);
        pid_t me = getpid();
        (void)!write(told[1], &me, sizeof me);
        if (self[0]) execv(self, argv);
        execv("/proc/self/exe", argv);
        (void)!write(told[1], "n", 1);
        _exit(127);
    }
    close(told[1]);
    if (!scroll) waitpid(pid, NULL, 0);
    // Its process number, and one byte more when it could not start.
    char got[sizeof(pid_t) + 1];
    size_t have = 0;
    for (ssize_t r; have < sizeof got && ((r = read(told[0], got + have, sizeof got - have)) > 0 || (r < 0 && errno == EINTR));) if (r > 0) have += (size_t)r;
    close(told[0]);
    int started = have == sizeof(pid_t);   // closed by the exec
    if (scroll) {
        if (!started) waitpid(pid, NULL, 0);
        int fd = started ? (int)syscall(SYS_pidfd_open, pid, 0) : -1;
        rl_thumb_scroll_until(fd, pid);   // without one they come back at once
    }
    return started ? 0 : 1;
}
