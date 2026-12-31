// A window of one clear pixel that takes the keyboard for a moment, on a connection of its own. GNOME
// has no other way in for what Wayland ties to the focused window: reading and setting the clipboard,
// asking for a permission (GNOME shows the question only for the app in front), and finding out which
// display is in use, which is where the desktop puts a new window.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

#include "protocols/xdg-shell.h"
#include "protocols/xdg-activation-v1.h"
#include "redeye_linux.h"

#define MAX_MIMES 64
struct RlFocus {
    struct wl_display *dpy;
    struct wl_registry *reg;
    struct wl_compositor *comp;
    struct wl_shm *shm;
    struct wl_seat *seat;
    struct wl_keyboard *kb;
    struct xdg_wm_base *wm;
    struct xdg_activation_v1 *act;
    struct wl_data_device_manager *mgr;
    struct wl_data_device *dev;
    struct wl_surface *surf;
    struct xdg_surface *xs;
    struct xdg_toplevel *top;
    struct { struct wl_output *out; char name[64]; } outs[RL_MAX_OUTPUTS];
    int nouts, on, shown, focused, cancelled, selected;
    uint32_t serial;
    struct wl_data_offer *seen, *offer;
    char mimes[MAX_MIMES][64];
    int nmimes;
    const uint8_t *data; size_t len;
};

static void o_geo(void *d, struct wl_output *o, int32_t x, int32_t y, int32_t w, int32_t h, int32_t s, const char *a, const char *b, int32_t t) { (void)d; (void)o; (void)x; (void)y; (void)w; (void)h; (void)s; (void)a; (void)b; (void)t; }
static void o_mode(void *d, struct wl_output *o, uint32_t f, int32_t w, int32_t h, int32_t r) { (void)d; (void)o; (void)f; (void)w; (void)h; (void)r; }
static void o_done(void *d, struct wl_output *o) { (void)d; (void)o; }
static void o_scale(void *d, struct wl_output *o, int32_t s) { (void)d; (void)o; (void)s; }
static void o_name(void *d, struct wl_output *o, const char *n) {
    struct RlFocus *f = d;
    for (int i = 0; i < f->nouts; i++) if (f->outs[i].out == o) { strncpy(f->outs[i].name, n, sizeof f->outs[i].name - 1); }
}
static void o_desc(void *d, struct wl_output *o, const char *n) { (void)d; (void)o; (void)n; }
static const struct wl_output_listener out_l = { o_geo, o_mode, o_done, o_scale, o_name, o_desc };

static void k_map(void *d, struct wl_keyboard *k, uint32_t f, int32_t fd, uint32_t n) { (void)d; (void)k; (void)f; (void)n; close(fd); }
static void k_enter(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s, struct wl_array *a) {
    (void)k; (void)s; (void)a;
    struct RlFocus *f = d;
    f->serial = serial; f->focused = 1;
}
static void k_leave(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s) { (void)k; (void)serial; (void)s; ((struct RlFocus *)d)->focused = 0; }
static void k_key(void *d, struct wl_keyboard *k, uint32_t s, uint32_t t, uint32_t key, uint32_t st) { (void)d; (void)k; (void)s; (void)t; (void)key; (void)st; }
static void k_mods(void *d, struct wl_keyboard *k, uint32_t s, uint32_t a, uint32_t b, uint32_t c, uint32_t g) { (void)d; (void)k; (void)s; (void)a; (void)b; (void)c; (void)g; }
static void k_rate(void *d, struct wl_keyboard *k, int32_t r, int32_t t) { (void)d; (void)k; (void)r; (void)t; }
static const struct wl_keyboard_listener kb_l = { k_map, k_enter, k_leave, k_key, k_mods, k_rate };
static void s_caps(void *d, struct wl_seat *s, uint32_t caps) {
    struct RlFocus *f = d;
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !f->kb) { f->kb = wl_seat_get_keyboard(s); wl_keyboard_add_listener(f->kb, &kb_l, f); }
}
static void s_name(void *d, struct wl_seat *s, const char *n) { (void)d; (void)s; (void)n; }
static const struct wl_seat_listener seat_l = { s_caps, s_name };
static void w_ping(void *d, struct xdg_wm_base *b, uint32_t serial) { (void)d; xdg_wm_base_pong(b, serial); }
static const struct xdg_wm_base_listener wm_l = { w_ping };

static void global(void *d, struct wl_registry *r, uint32_t name, const char *i, uint32_t v) {
    struct RlFocus *f = d;
    if (!strcmp(i, wl_compositor_interface.name)) f->comp = wl_registry_bind(r, name, &wl_compositor_interface, 1);
    else if (!strcmp(i, wl_shm_interface.name)) f->shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    else if (!strcmp(i, wl_seat_interface.name) && !f->seat) {
        f->seat = wl_registry_bind(r, name, &wl_seat_interface, v < 5 ? v : 5);
        wl_seat_add_listener(f->seat, &seat_l, f);
    } else if (!strcmp(i, xdg_wm_base_interface.name)) {
        f->wm = wl_registry_bind(r, name, &xdg_wm_base_interface, 1);
        xdg_wm_base_add_listener(f->wm, &wm_l, NULL);
    } else if (!strcmp(i, xdg_activation_v1_interface.name)) f->act = wl_registry_bind(r, name, &xdg_activation_v1_interface, 1);
    else if (!strcmp(i, wl_data_device_manager_interface.name)) f->mgr = wl_registry_bind(r, name, &wl_data_device_manager_interface, 1);
    else if (!strcmp(i, wl_output_interface.name) && v >= 4 && f->nouts < RL_MAX_OUTPUTS) {
        f->outs[f->nouts].out = wl_registry_bind(r, name, &wl_output_interface, 4);
        wl_output_add_listener(f->outs[f->nouts++].out, &out_l, f);
    }
}
static void gone(void *d, struct wl_registry *r, uint32_t name) { (void)d; (void)r; (void)name; }
static const struct wl_registry_listener reg_l = { global, gone };

static void f_mime(void *d, struct wl_data_offer *o, const char *m) {
    struct RlFocus *f = d;
    if (o == f->seen && f->nmimes < MAX_MIMES && strlen(m) < sizeof f->mimes[0]) strcpy(f->mimes[f->nmimes++], m);
}
static void f_actions(void *d, struct wl_data_offer *o, uint32_t a) { (void)d; (void)o; (void)a; }
static const struct wl_data_offer_listener offer_l = { f_mime, f_actions, f_actions };
static void d_offer(void *d, struct wl_data_device *v, struct wl_data_offer *o) {
    (void)v;
    struct RlFocus *f = d;
    f->seen = o; f->nmimes = 0;
    wl_data_offer_add_listener(o, &offer_l, f);
}
static void d_enter(void *d, struct wl_data_device *v, uint32_t s, struct wl_surface *w, wl_fixed_t x, wl_fixed_t y, struct wl_data_offer *o) { (void)d; (void)v; (void)s; (void)w; (void)x; (void)y; (void)o; }
static void d_none(void *d, struct wl_data_device *v) { (void)d; (void)v; }
static void d_motion(void *d, struct wl_data_device *v, uint32_t t, wl_fixed_t x, wl_fixed_t y) { (void)d; (void)v; (void)t; (void)x; (void)y; }
static void d_selection(void *d, struct wl_data_device *v, struct wl_data_offer *o) { (void)v; struct RlFocus *f = d; f->offer = o; f->selected = 1; }
static const struct wl_data_device_listener dev_l = { d_offer, d_enter, d_none, d_motion, d_none, d_selection };

static void u_enter(void *d, struct wl_surface *s, struct wl_output *o) {
    (void)s;
    struct RlFocus *f = d;
    for (int i = 0; i < f->nouts; i++) if (f->outs[i].out == o && f->on < 0) f->on = i;
}
static void u_leave(void *d, struct wl_surface *s, struct wl_output *o) { (void)d; (void)s; (void)o; }
static const struct wl_surface_listener surf_l = { .enter = u_enter, .leave = u_leave };

static void x_configure(void *d, struct xdg_surface *x, uint32_t serial) {
    struct RlFocus *f = d;
    xdg_surface_ack_configure(x, serial);
    if (f->shown) return;
    f->shown = 1;
    int fd = rl_shm_file(4);   // zeroes: one clear pixel
    struct wl_shm_pool *pool = wl_shm_create_pool(f->shm, fd, 4);
    struct wl_buffer *b = wl_shm_pool_create_buffer(pool, 0, 1, 1, 4, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    wl_surface_attach(f->surf, b, 0, 0);
    wl_surface_damage(f->surf, 0, 0, 1, 1);
    wl_surface_commit(f->surf);
}
static const struct xdg_surface_listener xs_l = { x_configure };
static void t_configure(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *a) { (void)d; (void)t; (void)w; (void)h; (void)a; }
static void t_close(void *d, struct xdg_toplevel *t) { (void)d; (void)t; }
static const struct xdg_toplevel_listener top_l = { .configure = t_configure, .close = t_close };

// Handles what arrives until `*flag`, or for `ms`.
static void until(struct RlFocus *f, const int *flag, int ms) {
    for (uint64_t end = rl_now() + (uint64_t)ms, now; !*flag && (now = rl_now()) < end;) {
        if (rl_prepare(f->dpy) < 0) return;
        wl_display_flush(f->dpy);
        struct pollfd p = { wl_display_get_fd(f->dpy), POLLIN, 0 };
        if (poll(&p, 1, (int)(end - now)) > 0) wl_display_read_events(f->dpy); else wl_display_cancel_read(f->dpy);
        if (wl_display_dispatch_pending(f->dpy) < 0) return;
    }
}
static void surface_gone(struct RlFocus *f) {
    if (f->top) xdg_toplevel_destroy(f->top);
    if (f->xs) xdg_surface_destroy(f->xs);
    if (f->surf) wl_surface_destroy(f->surf);
    f->top = NULL; f->xs = NULL; f->surf = NULL;
    wl_display_flush(f->dpy);
}

RlFocus *rl_focus_open(void) {
    struct RlFocus *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    f->on = -1;
    f->dpy = wl_display_connect(NULL);
    if (!f->dpy) { free(f); return NULL; }
    f->reg = wl_display_get_registry(f->dpy);
    wl_registry_add_listener(f->reg, &reg_l, f);
    wl_display_roundtrip(f->dpy);
    wl_display_roundtrip(f->dpy);
    if (!f->comp || !f->shm || !f->seat || !f->wm) { rl_focus_close(f); return NULL; }
    if (f->mgr) {
        f->dev = wl_data_device_manager_get_data_device(f->mgr, f->seat);
        wl_data_device_add_listener(f->dev, &dev_l, f);
    }
    f->surf = wl_compositor_create_surface(f->comp);
    wl_surface_add_listener(f->surf, &surf_l, f);
    f->xs = xdg_wm_base_get_xdg_surface(f->wm, f->surf);
    xdg_surface_add_listener(f->xs, &xs_l, f);
    f->top = xdg_surface_get_toplevel(f->xs);
    xdg_toplevel_add_listener(f->top, &top_l, f);
    xdg_toplevel_set_title(f->top, "Redeye");
    xdg_toplevel_set_app_id(f->top, "org.arenzana.redeye");
    wl_surface_commit(f->surf);
    const char *token = rl_activation_token();
    if (f->act && token) xdg_activation_v1_activate(f->act, token, f->surf);
    until(f, &f->focused, 1500);
    if (rl_debug()) dprintf(2, "redeye: small window %s\n", f->focused ? "has the keyboard" : "got no keyboard");
    return f;
}
int rl_focus_has(const RlFocus *f) { return f->focused; }
void rl_focus_close(RlFocus *f) {
    if (!f) return;
    surface_gone(f);
    wl_display_roundtrip(f->dpy);
    wl_display_disconnect(f->dpy);
    free(f);
}
// The index of the display the window came up on, -1 when that is not known.
int rl_focus_output(RlFocus *f) {
    int seen = 0;
    if (f->on < 0) until(f, &seen, 100);
    for (int i = 0; f->on >= 0 && f->outs[f->on].name[0] && i < rl_nout; i++) if (!strcmp(rl_out[i].name, f->outs[f->on].name)) return i;
    return -1;
}
// Whether the clipboard has `mime`; writes it to `fd` when it does (the caller reads the other end).
int rl_focus_receive(RlFocus *f, const char *mime, int fd) {
    until(f, &f->selected, 500);
    if (!f->offer || f->offer != f->seen) return 0;
    for (int i = 0; i < f->nmimes; i++) {
        if (strcmp(f->mimes[i], mime) != 0) continue;
        wl_data_offer_receive(f->offer, mime, fd);
        wl_display_flush(f->dpy);
        return 1;
    }
    return 0;
}

static void c_target(void *d, struct wl_data_source *s, const char *m) { (void)d; (void)s; (void)m; }
static void c_send(void *d, struct wl_data_source *s, const char *m, int32_t fd) {
    (void)s; (void)m;
    struct RlFocus *f = d;
    rl_send_all(fd, f->data, f->len);
    close(fd);
}
static void c_cancelled(void *d, struct wl_data_source *s) { (void)s; ((struct RlFocus *)d)->cancelled = 1; }
static const struct wl_data_source_listener src_l = { .target = c_target, .send = c_send, .cancelled = c_cancelled };
// The clipboard, but no keyboard yet: GNOME gives it to no window while its overview is open. Nothing can
// be pasted there either, so `ready` hears that it is done, and this process waits for the keyboard,
// which comes when the overview closes. Of several that wait, only the newest is still wanted.
#define LATER_MS 300000
void rl_focus_later(RlFocus *f, int ready) {
    const char *rt = getenv("XDG_RUNTIME_DIR");
    char path[1024], mine[32], now[32] = "";
    snprintf(path, sizeof path, "%s/redeye-copy", rt && *rt ? rt : "/tmp");
    int n = snprintf(mine, sizeof mine, "%ld", (long)getpid());
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return;
    int ok = write(fd, mine, (size_t)n) == n;
    close(fd);
    if (!ok) return;
    (void)!write(ready, "k", 1);
    until(f, &f->focused, LATER_MS);
    fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd >= 0) { ssize_t got = read(fd, now, sizeof now - 1); if (got > 0) now[got] = 0; close(fd); }
    if (!f->focused || strcmp(now, mine) != 0) _exit(0);
    unlink(path);
}
// Puts data on the clipboard and serves it until something else is copied. Writes 'k' to `ready` once
// it is there. Returns only when it could not (1), or when it is over (0).
int rl_focus_serve(RlFocus *f, const char *const *mimes, int n, const uint8_t *data, size_t len, int ready) {
    if (!f->dev || !f->focused) return 1;
    f->data = data; f->len = len;
    struct wl_data_source *s = wl_data_device_manager_create_data_source(f->mgr);
    wl_data_source_add_listener(s, &src_l, f);
    for (int i = 0; i < n; i++) wl_data_source_offer(s, mimes[i]);
    wl_data_device_set_selection(f->dev, s, f->serial);
    if (wl_display_roundtrip(f->dpy) < 0 || f->cancelled) return 1;
    surface_gone(f);
    (void)!write(ready, "k", 1);
    close(ready);
    while (!f->cancelled && wl_display_dispatch(f->dpy) >= 0) {}
    return 0;
}
