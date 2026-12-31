// The Linux host for Redeye: Wayland capture (wlr-screencopy, ext-image-copy-capture or the desktop's
// Screenshot portal), the overlay drawn with cairo, the clipboard, and window rectangles from the
// compositor (Hyprland's or sway's socket, or KWin).
// It reports raw facts and input; the rules live in src/*.blood, as on the other systems.
#define _GNU_SOURCE
#include <cairo.h>
#include <pango/pangocairo.h>
#include <wayland-client.h>
#include <wayland-cursor.h>
#include <xkbcommon/xkbcommon.h>
#include <xkbcommon/xkbcommon-compose.h>

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <math.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "protocols/wlr-layer-shell-unstable-v1.h"
#include "protocols/wlr-screencopy-unstable-v1.h"
#include "protocols/wlr-data-control-unstable-v1.h"
#include "protocols/xdg-output-unstable-v1.h"
#include "protocols/viewporter.h"
#include "protocols/xdg-shell.h"
#include "protocols/hyprland-toplevel-export-v1.h"
#include "protocols/xdg-decoration-unstable-v1.h"
#include "protocols/ext-image-copy-capture-v1.h"
#include "protocols/ext-image-capture-source-v1.h"
#include "protocols/ext-foreign-toplevel-list-v1.h"
#include "protocols/ext-data-control-v1.h"
#include "protocols/xdg-activation-v1.h"
#include "../common/canvas_script.h"
#include "redeye_linux.h"

typedef struct { uint32_t kind, key; double x, y; } RedeyeEvent;
typedef struct { uint32_t year, month, day, hour, minute, second; } RedeyeStamp;
enum { EV_NONE = 0, EV_DOWN = 1, EV_DRAG = 2, EV_UP = 3, EV_MOVE = 4, EV_KEY = 5 };
enum { KEY_ESCAPE = 1, KEY_SPACE = 2 };
enum { EVDEV_ESC = 1, EVDEV_SPACE = 57, BTN_LEFT_ = 0x110, BTN_RIGHT_ = 0x111 };

// REDEYE_DEBUG=1 prints input and surface events to stderr.
int rl_debug(void);
static int dbg(void) { return rl_debug(); }
int rl_debug(void) { static int v = -1; if (v < 0) v = getenv("REDEYE_DEBUG") != NULL; return v; }

// ---------------------------------------------------------------------------------------------
// Connection and outputs

struct wl_display *rl_dpy;
static struct wl_registry *g_reg;
struct wl_compositor *rl_comp;
struct wl_shm *rl_shm;
struct wl_seat *rl_seat;
static struct zxdg_output_manager_v1 *g_xdg_mgr;
struct zwlr_layer_shell_v1 *rl_layer_shell;
static struct zwlr_screencopy_manager_v1 *g_screencopy;
static uint32_t g_screencopy_ver;
static struct ext_image_copy_capture_manager_v1 *g_ext_copy;
static struct ext_output_image_capture_source_manager_v1 *g_ext_output;
static struct hyprland_toplevel_export_manager_v1 *g_toplevel_export;
static struct ext_foreign_toplevel_image_capture_source_manager_v1 *g_ext_window;
static uint32_t g_ext_list;       // the list of windows for it, bound only when it is needed
struct wp_viewporter *rl_viewporter;
struct xdg_wm_base *rl_wm_base;
struct wl_data_device_manager *rl_data_mgr;
struct zxdg_decoration_manager_v1 *rl_decoration;
struct xdg_activation_v1 *rl_activation;
RlOutput rl_out[RL_MAX_OUTPUTS];
int rl_nout;
int rl_last_output;

// Before waiting for the compositor: handles what is already here. -1 when the connection is dead, where
// going on would spin: its queue never empties.
int rl_prepare(struct wl_display *dpy) {
    while (wl_display_prepare_read(dpy) != 0) if (wl_display_dispatch_pending(dpy) < 0) return -1;
    return 0;
}

static void out_geometry(void *d, struct wl_output *o, int32_t x, int32_t y, int32_t pw, int32_t ph,
                         int32_t sub, const char *make, const char *model, int32_t transform) {
    (void)o; (void)pw; (void)ph; (void)sub; (void)make; (void)model;
    RlOutput *u = d; u->px = x; u->py = y; u->transform = transform;
}
static void out_mode(void *d, struct wl_output *o, uint32_t flags, int32_t w, int32_t h, int32_t refresh) {
    (void)o; (void)refresh;
    RlOutput *u = d;
    if (flags & WL_OUTPUT_MODE_CURRENT) { u->mode_w = w; u->mode_h = h; }
}
static void out_done(void *d, struct wl_output *o) { (void)o; ((RlOutput *)d)->known = 1; }
static void out_scale(void *d, struct wl_output *o, int32_t f) { (void)o; ((RlOutput *)d)->int_scale = f; }
static void out_name(void *d, struct wl_output *o, const char *name) {
    (void)o; snprintf(((RlOutput *)d)->name, sizeof ((RlOutput *)d)->name, "%s", name);
}
static void out_desc(void *d, struct wl_output *o, const char *s) { (void)d; (void)o; (void)s; }
static const struct wl_output_listener out_listener = {
    out_geometry, out_mode, out_done, out_scale, out_name, out_desc,
};

static void xo_pos(void *d, struct zxdg_output_v1 *x, int32_t lx, int32_t ly) { (void)x; RlOutput *u = d; u->now_x = lx; u->now_y = ly; }
static void xo_size(void *d, struct zxdg_output_v1 *x, int32_t w, int32_t h) { (void)x; RlOutput *u = d; u->now_w = w; u->now_h = h; }
static void xo_done(void *d, struct zxdg_output_v1 *x) { (void)d; (void)x; }
static void xo_name(void *d, struct zxdg_output_v1 *x, const char *name) {
    (void)x; RlOutput *u = d;
    if (!u->name[0]) snprintf(u->name, sizeof u->name, "%s", name);
}
static void xo_desc(void *d, struct zxdg_output_v1 *x, const char *s) { (void)d; (void)x; (void)s; }
static const struct zxdg_output_v1_listener xo_listener = { xo_pos, xo_size, xo_done, xo_name, xo_desc };

static void out_xdg(RlOutput *u) {
    if (!g_xdg_mgr || u->xdg) return;
    u->xdg = zxdg_output_manager_v1_get_xdg_output(g_xdg_mgr, u->out);
    zxdg_output_v1_add_listener(u->xdg, &xo_listener, u);
}

// Keyboards and pointers come and go (a dock, a virtual keyboard): follow the seat's capabilities.
static uint32_t g_caps;
static void sync_input(void);
static void seat_caps(void *d, struct wl_seat *seat, uint32_t caps) { (void)d; (void)seat; g_caps = caps; sync_input(); }
static void seat_name(void *d, struct wl_seat *seat, const char *name) { (void)d; (void)seat; (void)name; }
static const struct wl_seat_listener seat_listener = { seat_caps, seat_name };

static void reg_global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t ver) {
    (void)d;
    if (!strcmp(iface, wl_compositor_interface.name)) {
        rl_comp = wl_registry_bind(r, name, &wl_compositor_interface, ver < 4 ? ver : 4);
    } else if (!strcmp(iface, wl_shm_interface.name)) {
        rl_shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    } else if (!strcmp(iface, wl_seat_interface.name)) {
        if (!rl_seat) {
            rl_seat = wl_registry_bind(r, name, &wl_seat_interface, ver < 5 ? ver : 5);
            wl_seat_add_listener(rl_seat, &seat_listener, NULL);
        }
    } else if (!strcmp(iface, wl_output_interface.name)) {
        if (rl_nout < RL_MAX_OUTPUTS) {
            RlOutput *u = &rl_out[rl_nout++];
            memset(u, 0, sizeof *u);
            u->int_scale = 1;
            u->id = name;
            u->out = wl_registry_bind(r, name, &wl_output_interface, ver < 4 ? ver : 4);
            wl_output_add_listener(u->out, &out_listener, u);
            out_xdg(u);
        }
    } else if (!strcmp(iface, zxdg_output_manager_v1_interface.name)) {
        g_xdg_mgr = wl_registry_bind(r, name, &zxdg_output_manager_v1_interface, ver < 3 ? ver : 3);
    } else if (!strcmp(iface, zwlr_layer_shell_v1_interface.name)) {
        rl_layer_shell = wl_registry_bind(r, name, &zwlr_layer_shell_v1_interface, ver < 4 ? ver : 4);
    } else if (!strcmp(iface, zwlr_screencopy_manager_v1_interface.name)) {
        g_screencopy_ver = ver < 3 ? ver : 3;
        g_screencopy = wl_registry_bind(r, name, &zwlr_screencopy_manager_v1_interface, g_screencopy_ver);
    } else if (!strcmp(iface, ext_image_copy_capture_manager_v1_interface.name)) {
        g_ext_copy = wl_registry_bind(r, name, &ext_image_copy_capture_manager_v1_interface, 1);
    } else if (!strcmp(iface, ext_output_image_capture_source_manager_v1_interface.name)) {
        g_ext_output = wl_registry_bind(r, name, &ext_output_image_capture_source_manager_v1_interface, 1);
    } else if (!strcmp(iface, ext_foreign_toplevel_image_capture_source_manager_v1_interface.name)) {
        g_ext_window = wl_registry_bind(r, name, &ext_foreign_toplevel_image_capture_source_manager_v1_interface, 1);
    } else if (!strcmp(iface, ext_foreign_toplevel_list_v1_interface.name)) {
        g_ext_list = name;
    } else if (!strcmp(iface, xdg_activation_v1_interface.name)) {
        rl_activation = wl_registry_bind(r, name, &xdg_activation_v1_interface, 1);
    } else if (!strcmp(iface, hyprland_toplevel_export_manager_v1_interface.name)) {
        g_toplevel_export = wl_registry_bind(r, name, &hyprland_toplevel_export_manager_v1_interface, 1);
    } else if (!strcmp(iface, xdg_wm_base_interface.name)) {
        rl_wm_base = wl_registry_bind(r, name, &xdg_wm_base_interface, ver < 2 ? ver : 2);
    } else if (!strcmp(iface, wl_data_device_manager_interface.name)) {
        rl_data_mgr = wl_registry_bind(r, name, &wl_data_device_manager_interface, ver < 3 ? ver : 3);
    } else if (!strcmp(iface, zxdg_decoration_manager_v1_interface.name)) {
        rl_decoration = wl_registry_bind(r, name, &zxdg_decoration_manager_v1_interface, 1);
    } else if (!strcmp(iface, wp_viewporter_interface.name)) {
        rl_viewporter = wl_registry_bind(r, name, &wp_viewporter_interface, 1);
    }
}
static void reg_remove(void *d, struct wl_registry *r, uint32_t name) {
    (void)d; (void)r;
    for (int i = 0; i < rl_nout; i++) if (rl_out[i].id == name) rl_out[i].gone = 1;
}
static const struct wl_registry_listener reg_listener = { reg_global, reg_remove };

static char g_token[256];
void rl_activation_set(const char *token) { snprintf(g_token, sizeof g_token, "%s", token ? token : ""); }
const char *rl_activation_token(void) {
    static char given[256];
    const char *env = getenv("XDG_ACTIVATION_TOKEN");
    if (!g_token[0] && env) { rl_activation_set(env); unsetenv("XDG_ACTIVATION_TOKEN"); }
    memcpy(given, g_token, sizeof given);
    g_token[0] = 0;
    return given[0] ? given : NULL;
}

static void wm_ping(void *d, struct xdg_wm_base *b, uint32_t serial) { (void)d; xdg_wm_base_pong(b, serial); }
static const struct xdg_wm_base_listener wm_listener = { wm_ping };

static int g_pixel_layout;
static int ensure(void);
// Takes over what the compositor last said about the displays, and forgets those that are gone. The app
// runs for weeks: displays are plugged in, turned and unplugged under it.
static void outputs_settle(void) {
    int n = 0;
    for (int i = 0; i < rl_nout; i++) {
        RlOutput *u = &rl_out[i];
        if (u->gone) {
            if (u->xdg) zxdg_output_v1_destroy(u->xdg);
            if (wl_output_get_version(u->out) >= 3) wl_output_release(u->out); else wl_output_destroy(u->out);
            continue;
        }
        if (n != i) {
            rl_out[n] = *u;
            u = &rl_out[n];
            wl_output_set_user_data(u->out, u);
            if (u->xdg) zxdg_output_v1_set_user_data(u->xdg, u);
        }
        n++;
    }
    rl_nout = n;
    g_pixel_layout = 0;
    for (int i = 0; i < rl_nout; i++) {
        RlOutput *u = &rl_out[i];
        u->lx = u->now_x; u->ly = u->now_y; u->lw = u->now_w; u->lh = u->now_h;
        int across = (u->transform & 1) ? u->mode_h : u->mode_w, down = (u->transform & 1) ? u->mode_w : u->mode_h;
        if (u->lw <= 0 || u->lh <= 0) {   // no xdg-output: derive from the mode and integer scale
            int s = u->int_scale > 0 ? u->int_scale : 1;
            u->lx = u->px; u->ly = u->py; u->lw = across / s; u->lh = down / s;
        }
        // GNOME without fractional scaling lays displays out in pixels, and says so by giving a scaled
        // display its full size here. Windows on it are still measured in points.
        if (!g_screencopy && u->int_scale > 1 && u->lw == across) {
            g_pixel_layout = 1;
            u->lw /= u->int_scale; u->lh /= u->int_scale;
        }
    }
}
// Before a capture: what changed since the last one.
static void outputs_refresh(void) {
    if (wl_display_roundtrip(rl_dpy) < 0) return;
    for (int i = 0; i < rl_nout; i++) if (!rl_out[i].known) { wl_display_roundtrip(rl_dpy); break; }
    outputs_settle();
}
int rl_ensure(void) { return ensure(); }
// Connects once. 0 when a Wayland session with at least one output is there.
static int ensure(void) {
    static int tried, ok;
    if (tried) return ok ? 0 : 1;
    tried = 1;
    rl_dpy = wl_display_connect(NULL);
    if (!rl_dpy) return 1;
    g_reg = wl_display_get_registry(rl_dpy);
    wl_registry_add_listener(g_reg, &reg_listener, NULL);
    wl_display_roundtrip(rl_dpy);
    for (int i = 0; i < rl_nout; i++) out_xdg(&rl_out[i]);
    wl_display_roundtrip(rl_dpy);
    outputs_settle();
    if (rl_wm_base) xdg_wm_base_add_listener(rl_wm_base, &wm_listener, NULL);
    ok = rl_nout > 0 && rl_comp && rl_shm;
    return ok ? 0 : 1;
}

// An agent's request goes by the person's settings and by what the person does, not by what the agent put
// in the environment of the command: another HOME would bring other settings (no asking, no never list), and
// the variables for tests pick, answer or leave out steps. Runs before anything reads them.
__attribute__((constructor)) static void agent_environment(int argc, char **argv) {
    int agent = argc > 1 && !strcmp(argv[1], "agent");
    for (int i = 1; i < argc && !agent; i++)
        agent = !strcmp(argv[i], "--agent") || !strcmp(argv[i], "--want") || !strcmp(argv[i], "--reason") || !strcmp(argv[i], "--session");
    if (!agent) return;
    struct passwd *me = getpwuid(getuid());
    if (me && me->pw_dir && me->pw_dir[0] == '/') setenv("HOME", me->pw_dir, 1);
    // The previews' files are where the session has them.
    char run[64];
    snprintf(run, sizeof run, "/run/user/%u", (unsigned)getuid());
    if (access(run, W_OK) == 0) setenv("XDG_RUNTIME_DIR", run, 1);
    static const char *const tests[] = { "REDEYE_SELFTEST", "REDEYE_CAPTURE", "REDEYE_NO_PORTAL", "REDEYE_NO_TOPLEVEL_EXPORT",
                                         "REDEYE_THUMB_SNAPSHOT", "REDEYE_LOG", "REDEYE_DEBUG", "REDEYE_NO_EXTENSION",
                                         "REDEYE_STANDALONE" };
    for (size_t i = 0; i < sizeof tests / sizeof tests[0]; i++) unsetenv(tests[i]);
}

// Wayland has no per-app screen recording grant: always 1 for people. For an agent's request,
// 2 while the session is locked: a lock screen is the person saying nobody should look.
static int g_agent_run;
static int session_locked(void);
int32_t redeye_permission(void) { return (g_agent_run && session_locked()) ? 2 : 1; }
int rl_agent_run(void) { return g_agent_run; }
int32_t redeye_request_permission(void) { return 1; }
int32_t redeye_in_bundle(void) { return 0; }

int32_t redeye_display_count(void) {
    if (ensure()) return 0;
    outputs_refresh();
    return rl_nout;
}

int32_t redeye_display_info(uint32_t index, int64_t *x, int64_t *y, int64_t *w, int64_t *h, double *scale) {
    if (ensure() || index >= (uint32_t)rl_nout) return 1;
    RlOutput *u = &rl_out[index];
    *x = u->lx; *y = u->ly; *w = u->lw; *h = u->lh;
    // A rotated output reports its mode unrotated; compare the matching sides.
    int mw = u->mode_w, lw = u->lw;
    if ((u->transform & 1) && u->mode_h > 0) mw = u->mode_h;
    *scale = (mw > 0 && lw > 0) ? (double)mw / (double)lw : (double)u->int_scale;
    return 0;
}

// ---------------------------------------------------------------------------------------------
// Shared memory buffers

static int shm_file(size_t size);
int rl_shm_file(size_t size) { return shm_file(size); }
static int shm_file(size_t size) {
    int fd = memfd_create("redeye", MFD_CLOEXEC);
    if (fd < 0) return -1;
    if (ftruncate(fd, (off_t)size) != 0) { close(fd); return -1; }
    return fd;
}

// ---------------------------------------------------------------------------------------------
// Capture (wlr-screencopy)

typedef struct {
    uint32_t format, w, h, stride, flags;
    int have_buffer, copied, done, failed;
    void *data; size_t size;
    struct wl_buffer *buffer;
} Shot;

// Makes the shm buffer the compositor will copy into. 1 when it was made just now.
static int shot_make_buffer(Shot *s) {
    if (s->copied || !s->have_buffer) return 0;
    s->copied = 1;
    s->size = (size_t)s->stride * s->h;
    int fd = shm_file(s->size);
    if (fd < 0) { s->failed = 1; return 0; }
    s->data = mmap(NULL, s->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (s->data == MAP_FAILED) { s->data = NULL; close(fd); s->failed = 1; return 0; }
    struct wl_shm_pool *pool = wl_shm_create_pool(rl_shm, fd, (int32_t)s->size);
    s->buffer = wl_shm_pool_create_buffer(pool, 0, (int32_t)s->w, (int32_t)s->h, (int32_t)s->stride, s->format);
    wl_shm_pool_destroy(pool);
    close(fd);
    return 1;
}
static void shot_start_copy(Shot *s, struct zwlr_screencopy_frame_v1 *f) {
    if (shot_make_buffer(s)) zwlr_screencopy_frame_v1_copy(f, s->buffer);
}
static void sc_buffer(void *d, struct zwlr_screencopy_frame_v1 *f, uint32_t format, uint32_t w, uint32_t h, uint32_t stride) {
    Shot *s = d;
    if (!s->have_buffer) { s->format = format; s->w = w; s->h = h; s->stride = stride; s->have_buffer = 1; }
    if (g_screencopy_ver < 3) shot_start_copy(s, f);
}
static void sc_flags(void *d, struct zwlr_screencopy_frame_v1 *f, uint32_t flags) { (void)f; ((Shot *)d)->flags = flags; }
static void sc_ready(void *d, struct zwlr_screencopy_frame_v1 *f, uint32_t hi, uint32_t lo, uint32_t ns) {
    (void)f; (void)hi; (void)lo; (void)ns; ((Shot *)d)->done = 1;
}
static void sc_failed(void *d, struct zwlr_screencopy_frame_v1 *f) { (void)f; ((Shot *)d)->failed = 1; }
static void sc_damage(void *d, struct zwlr_screencopy_frame_v1 *f, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    (void)d; (void)f; (void)x; (void)y; (void)w; (void)h;
}
static void sc_dmabuf(void *d, struct zwlr_screencopy_frame_v1 *f, uint32_t format, uint32_t w, uint32_t h) {
    (void)d; (void)f; (void)format; (void)w; (void)h;
}
static void sc_buffer_done(void *d, struct zwlr_screencopy_frame_v1 *f) { shot_start_copy(d, f); }
static const struct zwlr_screencopy_frame_v1_listener sc_listener = {
    sc_buffer, sc_flags, sc_ready, sc_failed, sc_damage, sc_dmabuf, sc_buffer_done,
};

// One pixel of a shm frame as straight RGBA.
static inline void px_rgba(uint32_t format, const uint8_t *p, uint8_t *o) {
    uint32_t v;
    memcpy(&v, p, 4);
    switch (format) {
    case WL_SHM_FORMAT_XBGR8888: case WL_SHM_FORMAT_ABGR8888:
        o[0] = (uint8_t)v; o[1] = (uint8_t)(v >> 8); o[2] = (uint8_t)(v >> 16); break;
    case WL_SHM_FORMAT_XRGB2101010: case WL_SHM_FORMAT_ARGB2101010:
        o[0] = (uint8_t)(v >> 22); o[1] = (uint8_t)(v >> 12); o[2] = (uint8_t)(v >> 2); break;
    case WL_SHM_FORMAT_XBGR2101010: case WL_SHM_FORMAT_ABGR2101010:
        o[0] = (uint8_t)(v >> 2); o[1] = (uint8_t)(v >> 12); o[2] = (uint8_t)(v >> 22); break;
    default:   // XRGB8888, ARGB8888
        o[0] = (uint8_t)(v >> 16); o[1] = (uint8_t)(v >> 8); o[2] = (uint8_t)v; break;
    }
    o[3] = 255;
}
static int format_known(uint32_t f) {
    return f == WL_SHM_FORMAT_XRGB8888 || f == WL_SHM_FORMAT_ARGB8888 || f == WL_SHM_FORMAT_XBGR8888 ||
           f == WL_SHM_FORMAT_ABGR8888 || f == WL_SHM_FORMAT_XRGB2101010 || f == WL_SHM_FORMAT_ARGB2101010 ||
           f == WL_SHM_FORMAT_XBGR2101010 || f == WL_SHM_FORMAT_ABGR2101010;
}

// Waits for a capture to finish. 0 ok, 2 timed out (a display that is asleep never answers),
// 3 failed.
static int shot_wait(Shot *s) {
    wl_display_flush(rl_dpy);
    struct timespec t0; clock_gettime(CLOCK_MONOTONIC, &t0);
    while (!s->done && !s->failed) {
        struct pollfd pfd = { wl_display_get_fd(rl_dpy), POLLIN, 0 };
        if (rl_prepare(rl_dpy) < 0) return 3;
        wl_display_flush(rl_dpy);
        int pr = poll(&pfd, 1, 500);
        if (pr > 0) wl_display_read_events(rl_dpy); else wl_display_cancel_read(rl_dpy);
        if (wl_display_dispatch_pending(rl_dpy) < 0) { s->failed = 1; break; }
        struct timespec t1; clock_gettime(CLOCK_MONOTONIC, &t1);
        if (t1.tv_sec - t0.tv_sec >= 5) return 2;
    }
    return (s->failed || !s->data) ? 3 : 0;
}
// Copies pw x ph pixels starting at px,py out of a finished capture as straight RGBA.
static void shot_rgba(const Shot *s, int64_t px, int64_t py, int64_t pw, int64_t ph, uint8_t *buf) {
    int invert = (s->flags & ZWLR_SCREENCOPY_FRAME_V1_FLAGS_Y_INVERT) != 0;
    for (int64_t row = 0; row < ph; row++) {
        int64_t sr = py + row;
        if (invert) sr = (int64_t)s->h - 1 - sr;
        const uint8_t *src = (const uint8_t *)s->data + (size_t)sr * s->stride + (size_t)px * 4;
        uint8_t *dst = buf + (size_t)row * (size_t)pw * 4;
        for (int64_t col = 0; col < pw; col++) px_rgba(s->format, src + col * 4, dst + col * 4);
    }
}
static void shot_free(Shot *s) {
    if (s->buffer) wl_buffer_destroy(s->buffer);
    if (s->data) munmap(s->data, s->size);
    s->buffer = NULL; s->data = NULL;
}
static int black_out_excluded(uint8_t *buf, int64_t pw, int64_t ph, int64_t x, int64_t y, int64_t w, int64_t h);
static int g_nexcl;
static double shell_settle(void);
static void pump_for(int ms);
static double g_still;           // GNOME's windows as they were just before the picture (shell_settle)
static uint64_t g_look;
static int g_calm;               // elsewhere: the never list's windows stood still before the picture
static int never_settled(void);

// How a display is captured. wlr-screencopy where the compositor has it, else ext-image-copy-capture,
// else the desktop's Screenshot portal, which asks the user the first time. (KWin has an interface of
// its own that asks nobody; going around the user's answer is not for us.) REDEYE_CAPTURE=wlr|ext|portal
// picks one, for tests.
enum { CAP_WLR, CAP_EXT, CAP_PORTAL };
static int capture_way(void) {
    const char *want = getenv("REDEYE_CAPTURE");
    int ext = g_ext_copy && g_ext_output;
    if (want && !strcmp(want, "portal")) return CAP_PORTAL;
    if (want && !strcmp(want, "ext") && ext) return CAP_EXT;
    return g_screencopy ? CAP_WLR : ext ? CAP_EXT : CAP_PORTAL;
}

// A display's picture from one of the other two ways: upright, straight RGBA.
typedef struct { uint8_t *px; int64_t w, h; } Upright;

// ext-image-copy-capture
typedef struct { Shot s; uint32_t transform; int known; } ExtShot;
static void es_size(void *d, struct ext_image_copy_capture_session_v1 *x, uint32_t w, uint32_t h) { (void)x; ExtShot *e = d; e->s.w = w; e->s.h = h; }
static void es_format(void *d, struct ext_image_copy_capture_session_v1 *x, uint32_t f) {
    (void)x;
    ExtShot *e = d;
    // Eight bits a channel when there is a choice: more would only be thrown away.
    int plain = f == WL_SHM_FORMAT_XRGB8888 || f == WL_SHM_FORMAT_ARGB8888;
    if (format_known(f) && (!e->s.have_buffer || plain)) { e->s.format = f; e->s.have_buffer = 1; }
}
static void es_device(void *d, struct ext_image_copy_capture_session_v1 *x, struct wl_array *a) { (void)d; (void)x; (void)a; }
static void es_dmabuf(void *d, struct ext_image_copy_capture_session_v1 *x, uint32_t f, struct wl_array *a) { (void)d; (void)x; (void)f; (void)a; }
static void es_done(void *d, struct ext_image_copy_capture_session_v1 *x) { (void)x; ((ExtShot *)d)->known = 1; }
static void es_stopped(void *d, struct ext_image_copy_capture_session_v1 *x) { (void)x; ((ExtShot *)d)->s.failed = 1; }
static const struct ext_image_copy_capture_session_v1_listener es_listener = { es_size, es_format, es_device, es_dmabuf, es_done, es_stopped };
static void ef_transform(void *d, struct ext_image_copy_capture_frame_v1 *f, uint32_t t) { (void)f; ((ExtShot *)d)->transform = t; }
static void ef_damage(void *d, struct ext_image_copy_capture_frame_v1 *f, int32_t x, int32_t y, int32_t w, int32_t h) { (void)d; (void)f; (void)x; (void)y; (void)w; (void)h; }
static void ef_time(void *d, struct ext_image_copy_capture_frame_v1 *f, uint32_t hi, uint32_t lo, uint32_t ns) { (void)d; (void)f; (void)hi; (void)lo; (void)ns; }
static void ef_ready(void *d, struct ext_image_copy_capture_frame_v1 *f) { (void)f; ((ExtShot *)d)->s.done = 1; }
static void ef_failed(void *d, struct ext_image_copy_capture_frame_v1 *f, uint32_t why) {
    (void)f;
    if (dbg()) fprintf(stderr, "redeye: ext capture failed, reason %u\n", why);
    ((ExtShot *)d)->s.failed = 1;
}
static const struct ext_image_copy_capture_frame_v1_listener ef_listener = { ef_transform, ef_damage, ef_time, ef_ready, ef_failed };

// Turns a picture of a display as it is scanned out: turned (and maybe mirrored) by `transform`. 0 ok.
static int upright(const Shot *s, uint32_t transform, Upright *out) {
    int64_t bw = s->w, bh = s->h, t = transform & 3;
    int flip = (s->flags & ZWLR_SCREENCOPY_FRAME_V1_FLAGS_Y_INVERT) != 0;
    out->w = t & 1 ? bh : bw; out->h = t & 1 ? bw : bh;
    out->px = malloc((size_t)(out->w * out->h) * 4);
    if (!out->px) return 3;
    for (int64_t y = 0; y < out->h; y++) {
        uint8_t *o = out->px + (size_t)(y * out->w) * 4;
        for (int64_t x = 0; x < out->w; x++, o += 4) {
            int64_t ux = transform & 4 ? out->w - 1 - x : x, bx, by;
            if (t == 0) { bx = ux; by = y; }
            else if (t == 1) { bx = y; by = bh - 1 - ux; }
            else if (t == 2) { bx = bw - 1 - ux; by = bh - 1 - y; }
            else { bx = bw - 1 - y; by = ux; }
            if (flip) by = bh - 1 - by;
            px_rgba(s->format, (const uint8_t *)s->data + (size_t)by * s->stride + (size_t)bx * 4, o);
        }
    }
    return 0;
}

static int grab_source(struct ext_image_capture_source_v1 *src, Upright *out) {
    ExtShot e = {0};
    struct ext_image_copy_capture_session_v1 *ses = ext_image_copy_capture_manager_v1_create_session(g_ext_copy, src, 0);
    ext_image_copy_capture_session_v1_add_listener(ses, &es_listener, &e);
    struct ext_image_copy_capture_frame_v1 *f = NULL;
    uint64_t end = rl_now() + 5000;
    while (!e.known && !e.s.failed && rl_now() < end) if (rl_pump(500) < 0) e.s.failed = 1;
    int rc = e.s.failed ? 3 : !e.known ? 2 : !e.s.have_buffer || !e.s.w || !e.s.h ? 1 : 0;
    if (rc == 0) {
        e.s.stride = e.s.w * 4;
        f = ext_image_copy_capture_session_v1_create_frame(ses);
        ext_image_copy_capture_frame_v1_add_listener(f, &ef_listener, &e);
        if (shot_make_buffer(&e.s)) {
            ext_image_copy_capture_frame_v1_attach_buffer(f, e.s.buffer);
            ext_image_copy_capture_frame_v1_damage_buffer(f, 0, 0, (int32_t)e.s.w, (int32_t)e.s.h);
            ext_image_copy_capture_frame_v1_capture(f);
        }
        rc = shot_wait(&e.s);
    }
    if (rc == 0) rc = upright(&e.s, e.transform, out);
    shot_free(&e.s);
    if (f) ext_image_copy_capture_frame_v1_destroy(f);
    ext_image_copy_capture_session_v1_destroy(ses);
    ext_image_capture_source_v1_destroy(src);
    wl_display_flush(rl_dpy);
    return rc;
}
static int grab_ext(RlOutput *u, Upright *out) {
    return grab_source(ext_output_image_capture_source_manager_v1_create_source(g_ext_output, u->out), out);
}

// One window on its own, by the name the compositor gives it in ext-foreign-toplevel-list (sway 1.12).
typedef struct { const char *want; struct ext_foreign_toplevel_handle_v1 *all[512], *found; int n; } TopList;
static void tl_closed(void *d, struct ext_foreign_toplevel_handle_v1 *h) { TopList *l = d; if (l->found == h) l->found = NULL; }
static void tl_done(void *d, struct ext_foreign_toplevel_handle_v1 *h) { (void)d; (void)h; }
static void tl_text(void *d, struct ext_foreign_toplevel_handle_v1 *h, const char *s) { (void)d; (void)h; (void)s; }
static void tl_name(void *d, struct ext_foreign_toplevel_handle_v1 *h, const char *s) { TopList *l = d; if (!strcmp(s, l->want)) l->found = h; }
static const struct ext_foreign_toplevel_handle_v1_listener tl_handle = { tl_closed, tl_done, tl_text, tl_text, tl_name };
static void tl_new(void *d, struct ext_foreign_toplevel_list_v1 *x, struct ext_foreign_toplevel_handle_v1 *h) {
    (void)x;
    TopList *l = d;
    if (l->n == (int)(sizeof l->all / sizeof l->all[0])) { ext_foreign_toplevel_handle_v1_destroy(h); return; }
    l->all[l->n++] = h;
    ext_foreign_toplevel_handle_v1_add_listener(h, &tl_handle, l);
}
static void tl_finished(void *d, struct ext_foreign_toplevel_list_v1 *x) { (void)d; (void)x; }
static const struct ext_foreign_toplevel_list_v1_listener tl_listener = { tl_new, tl_finished };
static int grab_toplevel(const char *name, Upright *out) {
    TopList l = { .want = name };
    struct ext_foreign_toplevel_list_v1 *list = wl_registry_bind(g_reg, g_ext_list, &ext_foreign_toplevel_list_v1_interface, 1);
    ext_foreign_toplevel_list_v1_add_listener(list, &tl_listener, &l);
    int rc = wl_display_roundtrip(rl_dpy) < 0 || wl_display_roundtrip(rl_dpy) < 0 ? 3 : l.found ? 0 : 5;
    if (rc == 0) rc = grab_source(ext_foreign_toplevel_image_capture_source_manager_v1_create_source(g_ext_window, l.found), out);
    for (int i = 0; i < l.n; i++) ext_foreign_toplevel_handle_v1_destroy(l.all[i]);
    ext_foreign_toplevel_list_v1_destroy(list);
    wl_display_flush(rl_dpy);
    return rc;
}

// Where a display is in a picture of the whole desktop. Such a picture covers the box around all
// displays, at one scale (the densest display's). 0 when the picture does not have that box's shape:
// then nothing can be said about what is where, and there is no capture.
static int desktop_place(const RlOutput *u, int64_t w, int64_t h, double *x, double *y, double *ow, double *oh) {
    int64_t x0 = INT64_MAX, y0 = INT64_MAX, x1 = INT64_MIN, y1 = INT64_MIN, mine[4] = {0};
    for (int i = 0; i < rl_nout; i++) {
        const RlOutput *c = &rl_out[i];
        int64_t r[4] = { c->lx, c->ly, c->lw, c->lh };
        if (g_pixel_layout) { r[2] = (c->transform & 1) ? c->mode_h : c->mode_w; r[3] = (c->transform & 1) ? c->mode_w : c->mode_h; }
        if (r[0] < x0) x0 = r[0];
        if (r[1] < y0) y0 = r[1];
        if (r[0] + r[2] > x1) x1 = r[0] + r[2];
        if (r[1] + r[3] > y1) y1 = r[1] + r[3];
        if (c == u) memcpy(mine, r, sizeof r);
    }
    if (x1 <= x0 || y1 <= y0) return 0;
    double k = (double)w / (double)(x1 - x0);
    if (fabs((double)(y1 - y0) * k - (double)h) > 2 + k) return 0;
    *x = (double)(mine[0] - x0) * k; *y = (double)(mine[1] - y0) * k;
    *ow = (double)mine[2] * k; *oh = (double)mine[3] * k;
    return 1;
}
static int grab_portal(RlOutput *u, Upright *out) {
    cairo_surface_t *im = NULL;
    int rc = rl_portal_shot(&im);
    if (rc != 0) return rc;
    double x, y, w, h;
    if (!desktop_place(u, cairo_image_surface_get_width(im), cairo_image_surface_get_height(im), &x, &y, &w, &h)) {
        if (dbg()) fprintf(stderr, "redeye: the portal's picture does not match the displays\n");
        cairo_surface_destroy(im);
        return 3;
    }
    // At the display's own size, whatever the others' scale made of it.
    int turned = u->transform & 1;
    out->w = turned ? u->mode_h : u->mode_w; out->h = turned ? u->mode_w : u->mode_h;
    if (out->w <= 0 || out->h <= 0) { out->w = llround(w); out->h = llround(h); }
    cairo_surface_t *cs = cairo_image_surface_create(CAIRO_FORMAT_RGB24, (int)out->w, (int)out->h);
    cairo_t *cr = cairo_create(cs);
    int same = fabs(w - (double)out->w) < 1.5 && fabs(h - (double)out->h) < 1.5;
    if (same) cairo_set_source_surface(cr, im, -round(x), -round(y));
    else {
        cairo_scale(cr, (double)out->w / w, (double)out->h / h);
        cairo_set_source_surface(cr, im, -x, -y);
        cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
    }
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_flush(cs);
    out->px = malloc((size_t)(out->w * out->h) * 4);
    const uint8_t *data = cairo_image_surface_get_data(cs);
    if (!out->px || !data) rc = 3;
    for (int64_t row = 0; rc == 0 && row < out->h; row++)
        for (int64_t col = 0; col < out->w; col++)
            px_rgba(WL_SHM_FORMAT_XRGB8888, data + row * cairo_image_surface_get_stride(cs) + col * 4, out->px + (row * out->w + col) * 4);
    cairo_surface_destroy(cs);
    cairo_surface_destroy(im);
    return rc;
}

// Captures a rectangle given in global logical points into straight RGBA.
// 0 ok, 1 unsupported here, 2 timeout, 3 failed, 4 buffer too small, 6 the person or the desktop's
// settings do not allow it, 7 the never list cannot be kept because the windows are not known, 8 the
// app's previews could not be kept out of a picture for an agent, 9 as 7, because windows kept moving.
static int32_t grab_now(uint8_t *buf, size_t len, int64_t x, int64_t y, int64_t w, int64_t h,
                    uint32_t *out_w, uint32_t *out_h) {
    if (ensure()) return 1;
    rl_scroll_adjust(&y, &h);
    if (w <= 0 || h <= 0) return 3;
    // The output that holds the middle of the rectangle; else the first one it touches.
    RlOutput *u = NULL;
    int64_t mx = x + w / 2, my = y + h / 2;
    for (int i = 0; i < rl_nout && !u; i++) {
        RlOutput *c = &rl_out[i];
        if (mx >= c->lx && mx < c->lx + c->lw && my >= c->ly && my < c->ly + c->lh) u = c;
    }
    for (int i = 0; i < rl_nout && !u; i++) {
        RlOutput *c = &rl_out[i];
        if (x < c->lx + c->lw && x + w > c->lx && y < c->ly + c->lh && y + h > c->ly) u = c;
    }
    if (!u) return 3;
    rl_last_output = (int)(u - rl_out);

    if (g_nexcl) {
        g_still = g_screencopy ? 0 : shell_settle();
        g_calm = g_still != 0 || never_settled();
        if (!g_calm) return 11;
    }
    Shot s = {0};
    Upright up = {0};
    struct zwlr_screencopy_frame_v1 *f = NULL;
    int way = capture_way(), rc;
    // Hyprland's wlr-screencopy cuts a display that stands on its side to the lying one's shape, and
    // sway's gives it unturned. The newer protocol says how the picture is turned.
    if (way == CAP_WLR && u->transform && g_ext_copy && g_ext_output && !getenv("REDEYE_CAPTURE")) way = CAP_EXT;
    if (way == CAP_WLR) {
        f = zwlr_screencopy_manager_v1_capture_output(g_screencopy, 0, u->out);
        zwlr_screencopy_frame_v1_add_listener(f, &sc_listener, &s);
        rc = shot_wait(&s);
        if (rc == 0 && !format_known(s.format)) rc = 1;
        if (rc == 0 && u->transform && !getenv("HYPRLAND_INSTANCE_SIGNATURE")) {
            rc = upright(&s, (uint32_t)u->transform, &up);
            s.w = (uint32_t)up.w; s.h = (uint32_t)up.h;
        }
    } else {
        rc = way == CAP_EXT ? grab_ext(u, &up) : rl_cast_on() ? rl_cast_frame(&up.px, &up.w, &up.h) : grab_portal(u, &up);
        s.w = (uint32_t)up.w; s.h = (uint32_t)up.h;
    }
    if (rc == 0) {
        double sx = (double)s.w / (double)u->lw, sy = (double)s.h / (double)u->lh;
        int64_t px = (int64_t)((double)(x - u->lx) * sx + 0.5), py = (int64_t)((double)(y - u->ly) * sy + 0.5);
        int64_t pw = (int64_t)((double)w * sx + 0.5), ph = (int64_t)((double)h * sy + 0.5);
        if (px < 0) { pw += px; px = 0; }
        if (py < 0) { ph += py; py = 0; }
        if (px + pw > (int64_t)s.w) pw = (int64_t)s.w - px;
        if (py + ph > (int64_t)s.h) ph = (int64_t)s.h - py;
        if (pw <= 0 || ph <= 0) rc = 3;
        else if ((size_t)pw * (size_t)ph * 4 > len) rc = 4;
        else {
            if (up.px) for (int64_t row = 0; row < ph; row++) memcpy(buf + row * pw * 4, up.px + ((py + row) * up.w + px) * 4, (size_t)pw * 4);
            else shot_rgba(&s, px, py, pw, ph, buf);
            // Apps on the never list are taken out of the picture; when that cannot be done the
            // capture is refused instead of handed over.
            int kept = black_out_excluded(buf, pw, ph, u->lx + (int64_t)((double)px / sx), u->ly + (int64_t)((double)py / sy),
                                          (int64_t)((double)pw / sx + 0.5), (int64_t)((double)ph / sy + 0.5));
            if (kept != 0) {
                memset(buf, 0, (size_t)pw * (size_t)ph * 4);
                rc = kept == 2 ? 11 : 7;
            } else { *out_w = (uint32_t)pw; *out_h = (uint32_t)ph; }
        }
    }
    free(up.px);
    shot_free(&s);
    if (f) zwlr_screencopy_frame_v1_destroy(f);
    wl_display_flush(rl_dpy);
    return rc;
}

int32_t redeye_grab(uint8_t *buf, size_t len, int64_t x, int64_t y, int64_t w, int64_t h,
                    uint32_t *out_w, uint32_t *out_h) {
    int32_t rc = 3;
    // Again when they came back meanwhile, as when the desktop asked the person for a permission first.
    for (int i = 0; i < 2; i++) {
        int away = rl_previews_hide();
        if (!away) { rl_previews_back(); return 8; }
        // A stream still has the frames from before: let new ones come.
        if (away == 2 && rl_cast_on()) for (uint64_t end = rl_now() + 400, now; (now = rl_now()) < end;) if (rl_pump((int)(end - now)) < 0) break;
        // Again when a window moved meanwhile.
        for (int k = 0; k < 4; k++) {
            rc = grab_now(buf, len, x, y, w, h, out_w, out_h);
            if (!(rc == 7 && g_still > 0) && !(rc == 11 && g_calm)) break;
        }
        if (rc == 7 && g_still) rc = 11;
        if (rl_previews_back() || rc != 0) return rc;
    }
    memset(buf, 0, len);
    return 8;
}

// ---------------------------------------------------------------------------------------------
// Clipboard (data-control), served by a background process until something else is copied

typedef struct { const uint8_t *png; size_t len; int cancelled; const char *mime; struct zwlr_data_control_manager_v1 *mgr; struct wl_seat *seat; } Clip;

// Hands data to another app through its pipe. Qt's end does not block, so a full pipe is an error to wait
// out, not the end. An app that stops reading gets ten seconds. 0 when all of it went.
int rl_send_all(int fd, const void *data, size_t len) {
    const uint8_t *p = data;
    int flags = fcntl(fd, F_GETFL);
    if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    for (size_t at = 0; at < len;) {
        ssize_t n = write(fd, p + at, len - at);
        if (n > 0) { at += (size_t)n; continue; }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno != EAGAIN) return 1;
        struct pollfd f = { fd, POLLOUT, 0 };
        if (poll(&f, 1, 10000) <= 0) return 1;
    }
    return 0;
}

static void clip_send(void *d, struct zwlr_data_control_source_v1 *src, const char *mime, int32_t fd) {
    (void)src; (void)mime;
    Clip *c = d;
    rl_send_all(fd, c->png, c->len);
    close(fd);
}
static void clip_cancelled(void *d, struct zwlr_data_control_source_v1 *src) { (void)src; ((Clip *)d)->cancelled = 1; }
static const struct zwlr_data_control_source_v1_listener clip_listener = { clip_send, clip_cancelled };

// ext-data-control is wlr-data-control under its final name (KDE has only this one): the same
// messages with the same numbers. The object is made as the first and used as the second.
struct zwlr_data_control_manager_v1 *rl_ext_control(struct wl_registry *r, uint32_t name) {
    return wl_registry_bind(r, name, &ext_data_control_manager_v1_interface, 1);
}

static void clip_global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t ver) {
    Clip *c = d;
    if (!strcmp(iface, zwlr_data_control_manager_v1_interface.name)) {
        c->mgr = wl_registry_bind(r, name, &zwlr_data_control_manager_v1_interface, ver < 2 ? ver : 2);
    } else if (!strcmp(iface, ext_data_control_manager_v1_interface.name) && !c->mgr) {
        c->mgr = rl_ext_control(r, name);
    } else if (!strcmp(iface, wl_seat_interface.name) && !c->seat) {
        c->seat = wl_registry_bind(r, name, &wl_seat_interface, 1);
    }
}
static void clip_gone(void *d, struct wl_registry *r, uint32_t name) { (void)d; (void)r; (void)name; }
static const struct wl_registry_listener clip_reg_listener = { clip_global, clip_gone };

// Runs in the background process. Reports through `ready_fd`: 'k' once the selection is ours,
// 'n' if it cannot be.
static void clip_serve(const char *mime, const uint8_t *png, size_t len, int ready_fd) {
    Clip c = { png, len, 0, mime, NULL, NULL };
    struct wl_display *dpy = wl_display_connect(NULL);
    if (!dpy) { (void)!write(ready_fd, "n", 1); _exit(1); }
    struct wl_registry *reg = wl_display_get_registry(dpy);
    wl_registry_add_listener(reg, &clip_reg_listener, &c);
    wl_display_roundtrip(dpy);
    if (!c.mgr || !c.seat) {
        // GNOME: only a focused window may set the clipboard.
        wl_display_disconnect(dpy);
        RlFocus *f = rl_focus_open();
        const char *names[3] = { mime, "text/plain", "UTF8_STRING" };
        if (f && !rl_focus_has(f)) rl_focus_later(f, ready_fd);
        if (!f || rl_focus_serve(f, names, !strncmp(mime, "text/plain", 10) ? 3 : 1, png, len, ready_fd) != 0) { (void)!write(ready_fd, "n", 1); _exit(1); }
        _exit(0);
    }
    struct zwlr_data_control_device_v1 *dev = zwlr_data_control_manager_v1_get_data_device(c.mgr, c.seat);
    struct zwlr_data_control_source_v1 *src = zwlr_data_control_manager_v1_create_data_source(c.mgr);
    zwlr_data_control_source_v1_add_listener(src, &clip_listener, &c);
    zwlr_data_control_source_v1_offer(src, mime);
    if (!strncmp(mime, "text/plain", 10)) {
        zwlr_data_control_source_v1_offer(src, "text/plain");
        zwlr_data_control_source_v1_offer(src, "UTF8_STRING");
    }
    zwlr_data_control_device_v1_set_selection(dev, src);
    if (wl_display_roundtrip(dpy) < 0) { (void)!write(ready_fd, "n", 1); _exit(1); }
    (void)!write(ready_fd, "k", 1);
    close(ready_fd);
    while (!c.cancelled && wl_display_dispatch(dpy) >= 0) {}
    _exit(0);
}

// With a time limit: where only the window with the keyboard may set the clipboard, wl-copy waits for
// the keyboard for ever.
static int clip_wl_copy(const char *mime, const uint8_t *png, size_t len) {
    signal(SIGPIPE, SIG_IGN);
    if (access("/usr/bin/wl-copy", X_OK) != 0 && access("/usr/local/bin/wl-copy", X_OK) != 0) return 1;
    char cmd[128];
    snprintf(cmd, sizeof cmd, "timeout 3 wl-copy --type '%s'", mime);
    FILE *p = popen(cmd, "w");
    if (!p) return 1;
    size_t n = fwrite(png, 1, len, p);
    int st = pclose(p);
    return (n == len && st == 0) ? 0 : 1;
}

int rl_copy(const char *mime, const uint8_t *png, size_t len) {
    int pipefd[2];
    if (getenv("REDEYE_CLIPBOARD_WLCOPY") || pipe(pipefd) != 0) return clip_wl_copy(mime, png, len);
    signal(SIGPIPE, SIG_IGN);
    pid_t pid = fork();
    if (pid < 0) { close(pipefd[0]); close(pipefd[1]); return clip_wl_copy(mime, png, len); }
    if (pid == 0) {
        // Fork twice so the server is not our child and outlives us without becoming a zombie.
        pid_t inner = fork();
        if (inner != 0) _exit(inner < 0 ? 1 : 0);
        setsid();
        close(pipefd[0]);
        int nul = open("/dev/null", O_RDWR);
        if (nul >= 0) { dup2(nul, 0); dup2(nul, 1); dup2(nul, 2); if (nul > 2) close(nul); }
        for (int fd = 3; fd < 256; fd++) if (fd != pipefd[1]) close(fd);
        clip_serve(mime, png, len, pipefd[1]);
        _exit(0);
    }
    close(pipefd[1]);
    int st;
    waitpid(pid, &st, 0);
    char ok = 'n';
    struct pollfd pfd = { pipefd[0], POLLIN, 0 };
    if (poll(&pfd, 1, 3000) > 0) (void)!read(pipefd[0], &ok, 1);
    close(pipefd[0]);
    if (ok == 'k') return 0;
    return clip_wl_copy(mime, png, len);
}

int32_t redeye_copy_png(const uint8_t *png, size_t len) {
    if (redeye_script_active()) return 0;   // a scripted run leaves the clipboard alone
    return rl_copy("image/png", png, len);
}

// ---------------------------------------------------------------------------------------------
// Files and time

int32_t redeye_ensure_dir(const uint8_t *path, size_t len) {
    if (len == 0 || len >= 4096) return 1;
    char p[4096];
    memcpy(p, path, len); p[len] = 0;
    for (size_t i = 1; i <= len; i++) {
        if (p[i] == '/' || p[i] == 0) {
            char keep = p[i];
            p[i] = 0;
            if (mkdir(p, 0755) != 0 && errno != EEXIST) return 1;
            p[i] = keep;
        }
    }
    struct stat st;
    return (stat(p, &st) == 0 && S_ISDIR(st.st_mode)) ? 0 : 1;
}

void redeye_local_time(RedeyeStamp *out) {
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    out->year = (uint32_t)(tm.tm_year + 1900); out->month = (uint32_t)(tm.tm_mon + 1);
    out->day = (uint32_t)tm.tm_mday; out->hour = (uint32_t)tm.tm_hour;
    out->minute = (uint32_t)tm.tm_min; out->second = (uint32_t)tm.tm_sec;
}

// ---------------------------------------------------------------------------------------------
// Hyprland IPC: where the pointer is and which windows are on screen

static char *hypr_request(const char *cmd) {
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt) return NULL;
    char dir[256], sig[256] = "";
    snprintf(dir, sizeof dir, "%s/hypr", rt);
    const char *env = getenv("HYPRLAND_INSTANCE_SIGNATURE");
    char named[600] = "";
    if (env && *env) snprintf(named, sizeof named, "%s/%s/.socket.sock", dir, env);
    if (named[0] && access(named, F_OK) == 0) snprintf(sig, sizeof sig, "%s", env);
    else {
        // No signature in the environment (ssh, a systemd unit), or one of a session that is over: use the instance if there is one,
        // unless this session plainly belongs to another compositor.
        const char *desk = getenv("XDG_CURRENT_DESKTOP");
        if (getenv("SWAYSOCK") || (desk && *desk && !strcasestr(desk, "hyprland"))) return NULL;
        DIR *d = opendir(dir);
        if (!d) return NULL;
        int count = 0;
        struct dirent *e;
        while ((e = readdir(d))) {
            if (e->d_name[0] == '.') continue;
            char probe[600];
            snprintf(probe, sizeof probe, "%s/%s/.socket.sock", dir, e->d_name);
            if (access(probe, F_OK) == 0) { snprintf(sig, sizeof sig, "%s", e->d_name); count++; }
        }
        closedir(d);
        if (count != 1) return NULL;
    }
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    if (snprintf(addr.sun_path, sizeof addr.sun_path, "%s/%s/.socket.sock", dir, sig) >= (int)sizeof addr.sun_path) return NULL;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return NULL;
    struct timeval tv = { 2, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) != 0) { close(fd); return NULL; }
    if (send(fd, cmd, strlen(cmd), MSG_NOSIGNAL) < 0) { close(fd); return NULL; }
    size_t cap = 1 << 16, n = 0;
    ssize_t r;
    char *buf = malloc(cap);
    if (!buf) { close(fd); return NULL; }
    for (;;) {
        if (n + 4096 > cap) {
            char *bigger = realloc(buf, cap * 2);
            if (!bigger) { r = -1; break; }
            buf = bigger; cap *= 2;
        }
        r = read(fd, buf + n, cap - n - 1);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        n += (size_t)r;
        if (n > (1u << 24)) { r = -1; break; }
    }
    close(fd);
    buf[n] = 0;
    // Half an answer (Hyprland is stuck, or going away) is none: a missing window must not look like
    // one that is not there, or the never list would let it through.
    size_t at = strspn(buf, " \n");
    if (r < 0 || (buf[at] != '{' && buf[at] != '[')) { free(buf); return NULL; }
    return buf;
}

// A tiny JSON reader: enough to walk Hyprland's replies in place.
static const char *js_ws(const char *p) { while (*p && isspace((unsigned char)*p)) p++; return p; }
static const char *js_skip_string(const char *p) {
    p++;
    while (*p && *p != '"') { if (*p == '\\' && p[1]) p++; p++; }
    return *p ? p + 1 : p;
}
static const char *js_skip(const char *p) {
    p = js_ws(p);
    if (*p == '"') return js_skip_string(p);
    if (*p == '{' || *p == '[') {
        char close_ch = *p == '{' ? '}' : ']';
        p = js_ws(p + 1);
        while (*p && *p != close_ch) {
            if (close_ch == '}') {
                if (*p != '"') return p + strlen(p);
                p = js_ws(js_skip_string(p));
                if (*p == ':') p++;
            }
            const char *next = js_ws(js_skip(p));
            if (next == p) return p + strlen(p);   // malformed: stop rather than spin
            p = next;
            if (*p == ',') p = js_ws(p + 1);
        }
        return *p ? p + 1 : p;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']' && !isspace((unsigned char)*p)) p++;
    return p;
}
// Value of `key` in the object starting at `obj`, or NULL.
static const char *js_get(const char *obj, const char *key) {
    if (!obj) return NULL;
    const char *p = js_ws(obj);
    if (*p != '{') return NULL;
    p = js_ws(p + 1);
    size_t kl = strlen(key);
    while (*p && *p != '}') {
        if (*p != '"') return NULL;
        const char *ks = p + 1;
        const char *ke = js_skip_string(p);
        p = js_ws(ke);
        if (*p == ':') p = js_ws(p + 1);
        if ((size_t)(ke - 1 - ks) == kl && !strncmp(ks, key, kl)) return p;
        const char *next = js_ws(js_skip(p));
        if (next == p) return NULL;
        p = next;
        if (*p == ',') p = js_ws(p + 1);
    }
    return NULL;
}
// Element `i` of the array starting at `arr`, or NULL past the end.
static const char *js_at(const char *arr, int i) {
    if (!arr) return NULL;
    const char *p = js_ws(arr);
    if (*p != '[') return NULL;
    p = js_ws(p + 1);
    for (int k = 0; *p && *p != ']'; k++) {
        if (k == i) return p;
        const char *next = js_ws(js_skip(p));
        if (next == p) return NULL;
        p = next;
        if (*p == ',') p = js_ws(p + 1);
    }
    return NULL;
}
static double js_num(const char *v, double fallback) { return v ? strtod(v, NULL) : fallback; }
static int js_true(const char *v) { return v && !strncmp(v, "true", 4); }
static int js_str_eq(const char *v, const char *s) {
    if (!v || *v != '"') return 0;
    size_t n = strlen(s);
    return !strncmp(v + 1, s, n) && v[1 + n] == '"';
}

// Index of the display under the pointer; 0 when the compositor will not say.
uint32_t redeye_cursor_display(void) {
    if (ensure()) return 0;
    outputs_refresh();
    int i = rl_pointer_output();
    return i < 0 ? 0 : (uint32_t)i;
}
int rl_pointer_output(void) {
    if (ensure()) return -1;
    char *r = hypr_request("j/cursorpos");
    char *k = r || g_screencopy ? NULL : rl_kwin_state();
    char *g = r || k || g_screencopy ? NULL : rl_shell_state(0);
    if (g) {
        const char *c = js_get(g, "cursor");
        double gx = js_num(js_get(c, "x"), -1e9), gy = js_num(js_get(c, "y"), -1e9);
        free(g);
        for (int i = 0; i < rl_nout; i++) {
            RlOutput *u = &rl_out[i];
            double s = rl_shell_unit(i);
            if (gx >= u->lx && gx < u->lx + u->lw * s && gy >= u->ly && gy < u->ly + u->lh * s) return i;
        }
    }
    if (!r && !k) {
        if (rl_nout < 2 || rl_layer_shell) return -1;
        RlFocus *f = rl_focus_open();
        int on = f ? rl_focus_output(f) : -1;
        rl_focus_close(f);
        return on;
    }
    const char *at = r ? r : js_get(k, "cursor");
    double cx = js_num(js_get(at, "x"), -1e9), cy = js_num(js_get(at, "y"), -1e9);
    free(k);
    free(r);
    for (int i = 0; i < rl_nout; i++) {
        RlOutput *u = &rl_out[i];
        if (cx >= u->lx && cx < u->lx + u->lw && cy >= u->ly && cy < u->ly + u->lh) return i;
    }
    return -1;
}
double rl_output_scale(int i) {
    int64_t x, y, w, h;
    double s = 1;
    return i >= 0 && redeye_display_info((uint32_t)i, &x, &y, &w, &h, &s) == 0 && s > 0 ? s : 1;
}

// `popup`: nothing to pick or to list (a menu, a layer, less than 40 points of it on a display), but still
// something of an app that may be on the never list. `sure`: from GNOME, where a window counts however little
// of it shows. `astray`: it is not (only) where its rectangle says.
typedef struct { uint32_t id; char app[128], title[256], ext[40]; int64_t x, y, w, h; int rank, order, popup, sure, astray; } AWin;
#define MAX_AWIN 256
static int all_windows(AWin *out, int max);
static int excluded_app(const char *app);
static void app_name(char *app, size_t cap);
static void js_text(const char *v, char *out, size_t cap);
static int g_nexcl;
typedef struct { int64_t x, y, w, h; int rank; int order; } Win;
static int win_cmp(const void *a, const void *b) {
    const Win *p = a, *q = b;
    if (p->rank != q->rank) return p->rank - q->rank;
    return p->order - q->order;
}

// Windows on display `index`, front to back, as x,y,w,h in points relative to that display.
// Returns how many were written (at most cap / 4). Hyprland, KDE, and GNOME with
// Redeye's extension; elsewhere none.
int32_t redeye_windows(int64_t *out, size_t cap, uint32_t index) {
    if (ensure() || index >= (uint32_t)rl_nout) return 0;
    RlOutput *u = &rl_out[index];
    char *mons = hypr_request("j/monitors");
    if (!mons) {
        // Sway or KDE; GNOME with Redeye's extension.
        static AWin k[MAX_AWIN];
        int n = all_windows(k, MAX_AWIN);
        int32_t count = 0;
        for (int i = 0; i < n && (size_t)(count + 1) * 4 <= cap; i++) {
            int64_t wx = k[i].x - u->lx, wy = k[i].y - u->ly;
            if (k[i].popup || k[i].astray || wx >= u->lw || wy >= u->lh || wx + k[i].w <= 0 || wy + k[i].h <= 0) continue;
            int64_t r[4] = { wx, wy, k[i].w, k[i].h };
            memcpy(out + count++ * 4, r, sizeof r);
        }
        return count;
    }
    const char *mon = NULL;
    for (int i = 0; (mon = js_at(mons, i)); i++) {
        if (u->name[0] && js_str_eq(js_get(mon, "name"), u->name)) break;
        if (!u->name[0] && (int)js_num(js_get(mon, "x"), -1) == u->lx && (int)js_num(js_get(mon, "y"), -1) == u->ly) break;
    }
    if (!mon) { free(mons); return 0; }
    char active[128], special[128];
    js_text(js_get(js_get(mon, "activeWorkspace"), "name"), active, sizeof active);
    js_text(js_get(js_get(mon, "specialWorkspace"), "name"), special, sizeof special);
    free(mons);

    char *clients = hypr_request("j/clients");
    if (!clients) return 0;
    static Win wins[256];
    int n = 0;
    const char *c;
    for (int i = 0; (c = js_at(clients, i)) && n < 256; i++) {
        if (!js_true(js_get(c, "mapped")) || js_true(js_get(c, "hidden"))) continue;
        char ws[128];
        js_text(js_get(js_get(c, "workspace"), "name"), ws, sizeof ws);
        int on_special = special[0] && !strcmp(ws, special);
        if (strcmp(ws, active) && !on_special) continue;
        const char *at = js_get(c, "at"), *size = js_get(c, "size");
        Win w = {
            (int64_t)js_num(js_at(at, 0), 0) - u->lx, (int64_t)js_num(js_at(at, 1), 0) - u->ly,
            (int64_t)js_num(js_at(size, 0), 0), (int64_t)js_num(js_at(size, 1), 0), 0, 0,
        };
        if (w.w < 40 || w.h < 40) continue;
        // Under a full-screen window: cannot be seen, so cannot be clicked. An older Hyprland does not
        // say, so there a full-screen window goes before the others.
        const char *seen = js_get(c, "visible"), *full = js_get(c, "fullscreen");
        if (seen && !js_true(seen)) continue;
        int on_top = !seen && (js_true(full) || js_num(full, 0) >= 2);
        if (w.x >= u->lw || w.y >= u->lh || w.x + w.w <= 0 || w.y + w.h <= 0) continue;
        // Front to back: the special workspace, then floating windows, then tiled ones; within
        // each, most recently focused first.
        w.rank = on_special || on_top ? 0 : (js_true(js_get(c, "floating")) ? 1 : 2);
        w.order = (int)js_num(js_get(c, "focusHistoryID"), 1000);
        wins[n++] = w;
    }
    free(clients);
    qsort(wins, (size_t)n, sizeof wins[0], win_cmp);
    int32_t count = 0;
    for (int i = 0; i < n && (size_t)(count + 1) * 4 <= cap; i++) {
        out[count * 4 + 0] = wins[i].x; out[count * 4 + 1] = wins[i].y;
        out[count * 4 + 2] = wins[i].w; out[count * 4 + 3] = wins[i].h;
        count++;
    }
    return count;
}

// ---------------------------------------------------------------------------------------------
// What the agent commands need: the windows on screen by app and title, a capture of one window,
// and captures that leave named apps out of the picture.


// A text that was cut to fit loses the character the cut went through, not all of itself.
void rl_whole_utf8(char *s) {
    size_t n = strlen(s), at = n;
    while (at > 0 && n - at < 3 && ((unsigned char)s[at - 1] & 0xC0) == 0x80) at--;
    if (at == 0 || (unsigned char)s[at - 1] < 0xC0) return;
    unsigned char c = (unsigned char)s[at - 1];
    if (n - at + 1 < (c >= 0xF0 ? 4u : c >= 0xE0 ? 3u : 2u)) s[at - 1] = 0;
}

// A JSON string value as plain text. Tabs and line breaks become spaces (the list is
// tab-separated lines).
static void js_text(const char *v, char *out, size_t cap) {
    out[0] = 0;
    if (!v || *v != '"') return;
    size_t n = 0;
    for (const char *p = v + 1; *p && *p != '"' && n + 5 < cap; p++) {
        unsigned c = (unsigned char)*p;
        if (c == '\\' && p[1]) {
            p++;
            switch (*p) {
            case 'n': case 't': case 'r': case 'b': case 'f': c = ' '; break;
            case 'u': {
                unsigned u = 0;
                int ok = 1;
                for (int i = 1; i <= 4; i++) { if (!isxdigit((unsigned char)p[i])) { ok = 0; break; } }
                if (!ok) { c = '?'; break; }
                char hex[5] = { p[1], p[2], p[3], p[4], 0 };
                u = (unsigned)strtoul(hex, NULL, 16);
                p += 4;
                // A surrogate pair is one character.
                if (u >= 0xD800 && u < 0xDC00 && p[1] == '\\' && p[2] == 'u') {
                    char lo[5] = { p[3], p[4], p[5], p[6], 0 };
                    unsigned l = (unsigned)strtoul(lo, NULL, 16);
                    if (l >= 0xDC00 && l < 0xE000) { u = 0x10000 + ((u - 0xD800) << 10) + (l - 0xDC00); p += 6; }
                }
                if (u < 0x20) u = ' ';
                if (u >= 0xD800 && u < 0xE000) u = '?';
                n += (size_t)g_unichar_to_utf8(u, out + n);
                continue;
            }
            default: c = (unsigned char)*p; break;
            }
        }
        if (c < 0x20) c = ' ';
        out[n++] = (char)c;
    }
    out[n] = 0;
    rl_whole_utf8(out);
    if (!g_utf8_validate(out, -1, NULL)) out[0] = 0;
}

static int awin_cmp(const void *a, const void *b) {
    const AWin *p = a, *q = b;
    if (p->rank != q->rank) return p->rank - q->rank;
    return p->order - q->order;
}

// Hyprland: the mapped windows on the workspaces that are showing. A window's id is the low 32
// bits of its address, which is also the handle hyprland-toplevel-export takes.
static int awin_hyprland(AWin *out, int max) {
    char *mons = hypr_request("j/monitors");
    if (!mons) return -1;
    // Workspaces by name: a special one has no number in newer versions.
    char shown[64][128];
    int nshown = 0;
    const char *mon;
    for (int i = 0; (mon = js_at(mons, i)) && nshown < 62; i++) {
        js_text(js_get(js_get(mon, "activeWorkspace"), "name"), shown[nshown], sizeof shown[0]);
        if (shown[nshown][0]) nshown++;
        js_text(js_get(js_get(mon, "specialWorkspace"), "name"), shown[nshown], sizeof shown[0]);
        if (shown[nshown][0]) nshown++;
    }
    char *clients = hypr_request("j/clients");
    if (!clients) { free(mons); return -1; }
    int n = 0;
    const char *c;
    for (int i = 0; (c = js_at(clients, i)) && n < max; i++) {
        if (!js_true(js_get(c, "mapped")) || js_true(js_get(c, "hidden"))) continue;
        char ws[128];
        js_text(js_get(js_get(c, "workspace"), "name"), ws, sizeof ws);
        int visible = 0, special = !strncmp(ws, "special", 7);
        for (int k = 0; k < nshown; k++) if (!strcmp(shown[k], ws)) visible = 1;
        if (!visible) continue;
        AWin w = {0};
        char addr[40];
        js_text(js_get(c, "address"), addr, sizeof addr);
        w.id = (uint32_t)(strtoull(addr, NULL, 16) & 0xFFFFFFFFu);
        js_text(js_get(c, "class"), w.app, sizeof w.app);
        // An app can change its class: the never list goes by the first one too.
        char first[sizeof w.app];
        js_text(js_get(c, "initialClass"), first, sizeof first);
        app_name(first, sizeof first);
        if (first[0] && (!w.app[0] || excluded_app(first))) memcpy(w.app, first, sizeof first);
        js_text(js_get(c, "title"), w.title, sizeof w.title);
        const char *at = js_get(c, "at"), *size = js_get(c, "size");
        w.x = (int64_t)js_num(js_at(at, 0), 0); w.y = (int64_t)js_num(js_at(at, 1), 0);
        w.w = (int64_t)js_num(js_at(size, 0), 0); w.h = (int64_t)js_num(js_at(size, 1), 0);
        if (w.w < 1 || w.h < 1) continue;
        w.rank = special ? 0 : (js_true(js_get(c, "floating")) ? 1 : 2);
        w.order = (int)js_num(js_get(c, "focusHistoryID"), 1000);
        out[n++] = w;
    }
    free(clients);
    // Layers (launchers, panels, notifications) by their namespace or their program: for the never list only.
    char *layers = g_nexcl ? hypr_request("j/layers") : NULL;
    if (g_nexcl && !layers) n = -1;
    for (int i = 0; layers && (mon = js_at(mons, i)); i++) {
        char name[128];
        js_text(js_get(mon, "name"), name, sizeof name);
        const char *levels = js_get(js_get(layers, name), "levels");
        for (int k = 0; k < 4; k++) {
            const char level[2] = { (char)('0' + k), 0 }, *list = js_get(levels, level);
            for (int j = 0; list && (c = js_at(list, j)) && n < max; j++) {
                AWin w = { .popup = 1 };
                js_text(js_get(c, "namespace"), w.app, sizeof w.app);
                app_name(w.app, sizeof w.app);
                if (!excluded_app(w.app)) {
                    char path[64], comm[64] = "";
                    snprintf(path, sizeof path, "/proc/%d/comm", (int)js_num(js_get(c, "pid"), 0));
                    FILE *f = fopen(path, "r");
                    if (f) { if (fgets(comm, sizeof comm, f)) comm[strcspn(comm, "\n")] = 0; fclose(f); }
                    app_name(comm, sizeof comm);
                    if (!excluded_app(comm)) continue;
                    snprintf(w.app, sizeof w.app, "%s", comm);
                }
                w.x = (int64_t)js_num(js_get(c, "x"), 0); w.y = (int64_t)js_num(js_get(c, "y"), 0);
                w.w = (int64_t)js_num(js_get(c, "w"), 0); w.h = (int64_t)js_num(js_get(c, "h"), 0);
                out[n++] = w;
            }
        }
    }
    free(layers);
    free(mons);
    return n;
}

// Sway: the window tree over its IPC socket.
static char *sway_tree(void) {
    const char *path = getenv("SWAYSOCK");
    if (!path || !*path) return NULL;
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    if (strlen(path) >= sizeof a.sun_path) return NULL;
    strcpy(a.sun_path, path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return NULL;
    struct timeval tv = { 2, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    char *body = NULL;
    uint8_t head[14] = "i3-ipc";
    uint32_t zero = 0, type = 4;   // GET_TREE
    memcpy(head + 6, &zero, 4); memcpy(head + 10, &type, 4);
    if (connect(fd, (struct sockaddr *)&a, sizeof a) == 0 && write(fd, head, 14) == 14) {
        size_t got = 0;
        while (got < 14) { ssize_t r = read(fd, head + got, 14 - got); if (r <= 0) break; got += (size_t)r; }
        uint32_t len = 0;
        if (got == 14 && !memcmp(head, "i3-ipc", 6)) memcpy(&len, head + 6, 4);
        if (len > 0 && len < (64u << 20) && (body = malloc((size_t)len + 1))) {
            size_t at = 0;
            while (at < len) { ssize_t r = read(fd, body + at, len - at); if (r <= 0) break; at += (size_t)r; }
            if (at != len) { free(body); body = NULL; } else body[len] = 0;
        }
    }
    close(fd);
    return body;
}
static void awin_sway_walk(const char *node, AWin *out, int max, int *n, int depth) {
    if (!node || depth > 24) return;
    const char *pid = js_get(node, "pid");
    if (pid && *pid != 'n' && js_true(js_get(node, "visible")) && *n < max) {
        AWin w = {0};
        w.id = (uint32_t)js_num(js_get(node, "id"), 0);
        js_text(js_get(node, "app_id"), w.app, sizeof w.app);
        if (!w.app[0]) js_text(js_get(js_get(node, "window_properties"), "class"), w.app, sizeof w.app);
        js_text(js_get(node, "name"), w.title, sizeof w.title);
        js_text(js_get(node, "foreign_toplevel_identifier"), w.ext, sizeof w.ext);
        const char *r = js_get(node, "rect");
        w.x = (int64_t)js_num(js_get(r, "x"), 0); w.y = (int64_t)js_num(js_get(r, "y"), 0);
        w.w = (int64_t)js_num(js_get(r, "width"), 0); w.h = (int64_t)js_num(js_get(r, "height"), 0);
        w.rank = js_str_eq(js_get(node, "type"), "floating_con") ? 1 : 2;
        w.order = js_true(js_get(node, "focused")) ? 0 : 1 + *n;
        if (w.w > 0 && w.h > 0) out[(*n)++] = w;
    }
    const char *lists[2] = { js_get(node, "floating_nodes"), js_get(node, "nodes") };
    for (int k = 0; k < 2; k++) {
        const char *child;
        for (int i = 0; lists[k] && (child = js_at(lists[k], i)); i++) awin_sway_walk(child, out, max, n, depth + 1);
    }
}

// KDE Plasma: what KWin's script sends. The id is made from the window's own, which is a UUID.
static int awin_kwin(AWin *out, int max) {
    char *j = rl_kwin_state();
    if (!j) return -1;
    const char *list = js_get(j, "windows"), *c;
    int n = list ? 0 : -1;
    for (int i = 0; list && (c = js_at(list, i)) && n < max; i++) {
        AWin w = {0};
        char id[64];
        js_text(js_get(c, "id"), id, sizeof id);
        w.id = 2166136261u;
        for (const char *p = id; *p; p++) w.id = (w.id ^ (uint8_t)*p) * 16777619u;
        js_text(js_get(c, "app"), w.app, sizeof w.app);
        js_text(js_get(c, "title"), w.title, sizeof w.title);
        w.x = (int64_t)floor(js_num(js_get(c, "x"), 0)); w.y = (int64_t)floor(js_num(js_get(c, "y"), 0));
        w.w = (int64_t)ceil(js_num(js_get(c, "w"), 0)); w.h = (int64_t)ceil(js_num(js_get(c, "h"), 0));
        w.popup = js_true(js_get(c, "popup"));
        w.order = i;
        if (w.w > 0 && w.h > 0) out[n++] = w;
    }
    free(j);
    return n;
}

static const char *base_name(const char *p) { const char *s = p ? strrchr(p, '/') : NULL; return s ? s + 1 : p; }

// GNOME, with Redeye's extension. What the last list came with: a number that changes with everything that
// moves on the screen, for how long nothing has, and whether GNOME shows pictures of windows itself.
static struct { int here; double serial, quiet; int pictures; uint64_t look; } g_shell;
double rl_shell_unit(int i) { return g_pixel_layout && i >= 0 && i < rl_nout && rl_out[i].int_scale > 1 ? rl_out[i].int_scale : 1; }
static void app_name(char *app, size_t cap);
static int excluded_app(const char *app);
// A number that has to be there: null is what JavaScript makes of a place that GNOME does not know.
static double shell_num(const char *obj, const char *key) {
    const char *v = js_get(obj, key);
    while (v && isspace((unsigned char)*v)) v++;
    return v && (*v == '-' || isdigit((unsigned char)*v)) ? js_num(v, NAN) : NAN;
}
static int awin_shell(AWin *out, int max, int titles) {
    g_shell.here = 0;
    char *j = rl_shell_state(titles);
    if (!j) return -1;
    const char *list = js_get(j, "windows"), *c;
    g_shell.serial = js_num(js_get(j, "serial"), 0);
    g_shell.quiet = js_num(js_get(j, "quiet"), 0);
    g_shell.pictures = !js_get(j, "pictures") || js_true(js_get(j, "pictures"));
    // And what it said of them: GNOME 46 can draw a window in another size without telling anybody.
    g_shell.look = 1469598103934665603ull;
    for (const char *p = list; p && *p; p++) g_shell.look = (g_shell.look ^ (uint8_t)*p) * 1099511628211ull;
    int n = list && g_shell.serial > 0 ? 0 : -1;
    for (int i = 0; n >= 0 && (c = js_at(list, i)); i++) {
        AWin w = { .sure = 1, .order = i };
        w.id = (uint32_t)js_num(js_get(c, "id"), 0);
        js_text(js_get(c, "title"), w.title, sizeof w.title);
        w.popup = js_true(js_get(c, "popup"));
        w.astray = js_true(js_get(c, "astray"));
        // An app has several names here. One of them on the never list is enough.
        const char *apps = js_get(c, "apps"), *a;
        for (int k = 0; apps && (a = js_at(apps, k)); k++) {
            char name[sizeof w.app];
            js_text(a, name, sizeof name);
            app_name(name, sizeof name);
            if (k == 0 || excluded_app(name)) snprintf(w.app, sizeof w.app, "%s", name);
            if (excluded_app(name)) break;
        }
        double x = shell_num(c, "x"), y = shell_num(c, "y"), ww = shell_num(c, "w"), wh = shell_num(c, "h");
        if (!w.id || isnan(x + y + ww + wh)) { n = -1; break; }
        // GNOME can lay displays out in pixels, where a point is not the same everywhere: there a window
        // on two displays is one entry for each. The first, the one listed, is where most of it is.
        int first = n, best = -1;
        double most = 0;
        for (int u = 0; u < rl_nout; u++) {
            double s = rl_shell_unit(u), ox = rl_out[u].lx, oy = rl_out[u].ly;
            double iw = fmin(x + ww, ox + rl_out[u].lw * s) - fmax(x, ox), ih = fmin(y + wh, oy + rl_out[u].lh * s) - fmax(y, oy);
            if (iw <= 0 || ih <= 0) continue;
            if (n == max) { n = -1; break; }   // more than can be handled: then none are known
            w.x = (int64_t)floor(ox + (x - ox) / s); w.y = (int64_t)floor(oy + (y - oy) / s);
            w.w = (int64_t)ceil(ww / s); w.h = (int64_t)ceil(wh / s);
            if (iw * ih > most) { most = iw * ih; best = n; }
            out[n++] = w;
            if (!g_pixel_layout) break;
        }
        // Shown somewhere else than where it is: that it has no place on a display says nothing.
        if (n == first && w.astray) {
            if (n == max) { n = -1; break; }
            w.popup = 1;
            out[n++] = w;
            best = first;
        }
        for (int k = first; n >= 0 && k < n; k++) if (k != best) out[k].popup = 1;
    }
    free(j);
    if (n >= 0) g_shell.here = 1;
    return n;
}
int rl_shell_rooms(RlRoom out[RL_MAX_OUTPUTS]) {
    char *j = rl_shell_state(0);
    if (!j) return 0;
    for (int u = 0; u < rl_nout; u++) {
        out[u] = (RlRoom){ 0, 0, (int)rl_out[u].lw, (int)rl_out[u].lh };
        const char *list = js_get(j, "monitors"), *c;
        for (int i = 0; list && (c = js_at(list, i)); i++) {
            double x = js_num(js_get(c, "x"), -1e9), y = js_num(js_get(c, "y"), -1e9), s = rl_shell_unit(u);
            if (fabs(x - rl_out[u].lx) > 1 || fabs(y - rl_out[u].ly) > 1) continue;
            const char *k = js_get(c, "work");
            double w = js_num(js_get(k, "w"), 0), h = js_num(js_get(k, "h"), 0);
            if (w > 0 && h > 0) out[u] = (RlRoom){ (int)((js_num(js_get(k, "x"), x) - x) / s), (int)((js_num(js_get(k, "y"), y) - y) / s), (int)(w / s), (int)(h / s) };
        }
    }
    free(j);
    return 1;
}
// Before a picture that has to leave apps out: waits until nothing has moved for a moment (GNOME slides
// and fades windows for a quarter of a second). The number to compare afterwards; 0 without the extension.
#define STILL_MS 600
static double shell_settle(void) {
    static AWin w[MAX_AWIN];
    for (uint64_t end = rl_now() + 4000; awin_shell(w, MAX_AWIN, 0) >= 0;) {
        if (g_shell.quiet >= STILL_MS) { g_look = g_shell.look; return g_shell.serial; }
        if (rl_now() >= end) return -1;
        pump_for((int)(STILL_MS - g_shell.quiet) + 10);
    }
    return 0;
}

// Whether the session is locked: Hyprland says so itself; elsewhere a screen locker running on
// this Wayland display means it is, and GNOME and KDE are asked.
static int session_locked(void) {
    if (!ensure() && !g_screencopy && rl_desk_locked()) return 1;
    char *lk = hypr_request("j/locked");
    if (lk) { int on = js_true(js_get(lk, "locked")); free(lk); return on; }
    static const char *lockers[] = { "swaylock", "hyprlock", "gtklock", "waylock", "swaylock-effects" };
    const char *mine = base_name(getenv("WAYLAND_DISPLAY"));   // a full path is allowed there
    DIR *d = opendir("/proc");
    if (!d) return 0;
    int locked = 0;
    struct dirent *e;
    while (!locked && (e = readdir(d))) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        char path[300], comm[64] = "";
        snprintf(path, sizeof path, "/proc/%s/comm", e->d_name);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        if (fgets(comm, sizeof comm, f)) comm[strcspn(comm, "\n")] = 0;
        fclose(f);
        int known = 0;
        for (size_t i = 0; i < sizeof lockers / sizeof lockers[0] && !known; i++) known = !strncmp(comm, lockers[i], 15);
        if (!known) continue;
        // Ours only when it runs on this display (another session's locker says nothing here).
        snprintf(path, sizeof path, "/proc/%s/environ", e->d_name);
        f = fopen(path, "r");
        if (!f) continue;
        static char env[65536];
        size_t n = fread(env, 1, sizeof env - 1, f);
        fclose(f);
        env[n] = 0;
        const char *theirs = NULL;
        for (size_t at = 0; at < n; at += strlen(env + at) + 1)
            if (!strncmp(env + at, "WAYLAND_DISPLAY=", 16)) theirs = base_name(env + at + 16);
        locked = mine && theirs ? !strcmp(mine, theirs) : 1;
    }
    closedir(d);
    return locked;
}

// The name people know an app by: the Name of its desktop entry ("1Password" for the app id
// "1password", "KeePassXC" for "org.keepassxc.KeePassXC"), which is what the never list and
// `--app` use, as on the Mac. The app id itself when no entry is found.
static int desktop_name(const char *file, const char *wm_class, char *out, size_t cap) {
    FILE *f = fopen(file, "r");
    if (!f) return 0;
    char line[512], name[128] = "";
    int in_entry = 0, class_ok = wm_class == NULL;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0] == '[') { if (in_entry) break; in_entry = !strcmp(line, "[Desktop Entry]"); continue; }
        if (!in_entry) continue;
        if (!strncmp(line, "Name=", 5) && !name[0]) snprintf(name, sizeof name, "%s", line + 5);
        else if (wm_class && !strncmp(line, "StartupWMClass=", 15) && !strcasecmp(line + 15, wm_class)) class_ok = 1;
    }
    fclose(f);
    if (!name[0] || !class_ok) return 0;
    snprintf(out, cap, "%s", name);
    return 1;
}
static int desktop_lookup(const char *id, char *out, size_t cap, char *entry, size_t entry_cap) {
    char dirs[4096];
    const char *dh = getenv("XDG_DATA_HOME"), *dd = getenv("XDG_DATA_DIRS"), *hm = getenv("HOME");
    if (dh && *dh) snprintf(dirs, sizeof dirs, "%s:%s", dh, dd && *dd ? dd : "/usr/local/share:/usr/share");
    else snprintf(dirs, sizeof dirs, "%s/.local/share:%s", hm ? hm : "", dd && *dd ? dd : "/usr/local/share:/usr/share");
    size_t idn = strlen(id);
    // First by file name (the app id is the entry's name, give or take case and a reverse-DNS
    // prefix), then by the window class an entry declares.
    for (int pass = 0; pass < 2; pass++) {
        char copy[4096];
        snprintf(copy, sizeof copy, "%s", dirs);
        for (char *save = NULL, *dir = strtok_r(copy, ":", &save); dir; dir = strtok_r(NULL, ":", &save)) {
            char apps[1100];
            snprintf(apps, sizeof apps, "%s/applications", dir);
            DIR *d = opendir(apps);
            if (!d) continue;
            struct dirent *e;
            while ((e = readdir(d))) {
                size_t n = strlen(e->d_name);
                if (n < 9 || strcmp(e->d_name + n - 8, ".desktop") != 0) continue;
                size_t stem = n - 8;
                char file[1400];
                snprintf(file, sizeof file, "%s/%s", apps, e->d_name);
                int hit = 0;
                if (pass == 0) {
                    int whole = stem == idn && !strncasecmp(e->d_name, id, idn);
                    int tail = stem > idn && e->d_name[stem - idn - 1] == '.' && !strncasecmp(e->d_name + stem - idn, id, idn);
                    hit = (whole || tail) && desktop_name(file, NULL, out, cap);
                } else hit = desktop_name(file, id, out, cap);
                if (hit) { snprintf(entry, entry_cap, "%.*s", (int)stem, e->d_name); closedir(d); return 1; }
            }
            closedir(d);
        }
    }
    return 0;
}
static const char *never_entry(const char *const *names, int n);
static void app_name(char *app, size_t cap) {
    static struct { char id[128], name[128]; } seen[64];
    static int nseen;
    if (!app[0]) return;
    for (int i = 0; i < nseen; i++)
        if (!strcmp(seen[i].id, app)) { snprintf(app, cap, "%s", seen[i].name); return; }
    char name[128], entry[160] = "";
    if (!desktop_lookup(app, name, sizeof name, entry, sizeof entry)) snprintf(name, sizeof name, "%s", app);
    // An app on the never list goes by its name there, whichever of its names that is, so that the core
    // recognizes it: the one it shows, its app id with or without the reverse-DNS part, its desktop entry's.
    const char *dot = strrchr(app, '.'), *names[] = { name, app, dot && dot[1] ? dot + 1 : app, entry };
    const char *never = never_entry(names, 4);
    if (never) snprintf(name, sizeof name, "%s", never);
    for (char *c = name; *c; c++) if (*c == '\t' || *c == '\n') *c = ' ';
    if (nseen < 64) {
        snprintf(seen[nseen].id, sizeof seen[nseen].id, "%s", app);
        snprintf(seen[nseen].name, sizeof seen[nseen].name, "%s", name);
        nseen++;
    }
    snprintf(app, cap, "%s", name);
}

// Ordinary windows on screen, front to back, in global points. -1 when this compositor does not
// tell us about windows (GNOME without Redeye's extension).
static int g_titles;             // the list is for `redeye agent windows`
static int all_windows(AWin *out, int max) {
    int n = -1;
    char *tree = sway_tree();
    if (tree) {
        n = 0;
        awin_sway_walk(tree, out, max, &n, 0);
        free(tree);
    } else n = awin_hyprland(out, max);
    if (n < 0 && !g_screencopy) n = awin_kwin(out, max);
    if (n < 0 && !g_screencopy) n = awin_shell(out, max, g_titles);
    if (n >= max) n = -1;   // more than can be handled: then none are known
    // Only what is on a display: a scrolling layout keeps windows beside the screen.
    int kept = 0;
    for (int i = 0; i < n; i++) {
        int on = 0, enough = 0;
        for (int k = 0; k < rl_nout; k++) {
            RlOutput *u = &rl_out[k];
            int64_t x0 = out[i].x > u->lx ? out[i].x : u->lx, x1 = out[i].x + out[i].w < u->lx + u->lw ? out[i].x + out[i].w : u->lx + u->lw;
            int64_t y0 = out[i].y > u->ly ? out[i].y : u->ly, y1 = out[i].y + out[i].h < u->ly + u->lh ? out[i].y + out[i].h : u->ly + u->lh;
            if (x1 - x0 > -4 && y1 - y0 > -4) on = 1;   // its border may still show
            if (x1 - x0 >= 40 && y1 - y0 >= 40) enough = 1;
        }
        if (!enough || !out[i].id) out[i].popup = 1;   // too little to name or pick, but still to be blacked out
        if (out[i].sure) on = 1;
        if (on) out[kept++] = out[i];
    }
    if (n > 0) n = kept;
    if (n > 1) qsort(out, (size_t)n, sizeof out[0], awin_cmp);
    for (int i = 0; i < n; i++) app_name(out[i].app, sizeof out[i].app);
    return n;
}

// Apps never to capture, as given by the core (one name per line).
static char (*g_excl)[128];
static int g_excl_lost;          // no memory for all of them: then nothing is handed over
void redeye_grab_exclude(const uint8_t *names, size_t n) {
    g_agent_run = 1;   // only `redeye agent ...` sets a never list
    g_nexcl = 0;
    size_t at = 0;
    while (at < n) {
        size_t end = at;
        while (end < n && names[end] != '\n') end++;
        size_t a = at, b = end;
        while (a < b && isspace(names[a])) a++;
        while (b > a && isspace(names[b - 1])) b--;
        if (b > a) {
            char (*more)[128] = realloc(g_excl, sizeof *g_excl * (size_t)(g_nexcl + 1));
            if (!more) { g_excl_lost = 1; return; }
            g_excl = more;
            // Cut as the windows' own names are.
            snprintf(g_excl[g_nexcl++], sizeof *g_excl, "%.*s", (int)(b - a), (const char *)names + a);
        }
        at = end + 1;
    }
}
// Names are compared without regard to case: "1password" and "1Password" are the same app.
static const char *never_entry(const char *const *names, int n) {
    for (int i = 0; i < g_nexcl; i++) for (int k = 0; k < n; k++) if (names[k][0] && !strcasecmp(g_excl[i], names[k])) return g_excl[i];
    return NULL;
}
static int excluded_app(const char *app) { return never_entry(&app, 1) != NULL; }
// Of an app on the never list, or of one that does not say which it is.
static int kept_back(const AWin *w) { return g_nexcl > 0 && (!w->app[0] || excluded_app(w->app)); }

// Where the windows of these apps are, as one number.
static uint64_t g_never, g_never_since, g_never_at;
static uint64_t never_look(const AWin *w, int n) {
    uint64_t h = 1469598103934665603ull;
    for (int i = 0; i < n; i++) {
        if (!kept_back(&w[i])) continue;
        int64_t v[5] = { w[i].id, w[i].x, w[i].y, w[i].w, w[i].h };
        for (size_t k = 0; k < sizeof v; k++) h = (h ^ ((const uint8_t *)v)[k]) * 1099511628211ull;
    }
    return h;
}
// For how long a window can still be drawn after it was closed or moved. On Hyprland that is the person's
// choice (0.8 s when they made none), with a little more for a slow machine.
static uint64_t still_ms(void) {
    double most = STILL_MS / 100;
    char *j = hypr_request("j/animations");
    const char *list = j ? js_at(j, 0) : NULL, *c;
    for (int i = 0; list && (c = js_at(list, i)); i++) {
        char name[64];
        js_text(js_get(c, "name"), name, sizeof name);
        double speed = js_num(js_get(c, "speed"), 0);
        if (strncmp(name, "border", 6) != 0 && js_true(js_get(c, "enabled")) && speed > most) most = speed;
    }
    free(j);
    return most > STILL_MS / 100 ? (uint64_t)(fmin(most, 100) * 100) + 200 : STILL_MS;
}
// Waits until they have stood still for a moment: one that was closed or moved just now is still drawn
// where it was, sliding or fading. 0 when they never do; when they are not known, the picture finds out.
static int never_settled(void) {
    static AWin w[MAX_AWIN];
    uint64_t still = still_ms();
    for (uint64_t end = rl_now() + 4000 + still;;) {
        int n = all_windows(w, MAX_AWIN);
        if (n < 0) return 1;
        uint64_t look = never_look(w, n), now = rl_now();
        if (look != g_never || !g_never_at || now - g_never_at > 400) { g_never = look; g_never_since = now; }
        g_never_at = now;
        if (now - g_never_since >= still) return 1;
        if (now >= end) return 0;
        pump_for(100);
    }
}

// Blacks out the windows of excluded apps in a capture of the rectangle x,y,w,h (global points)
// held in buf as pw x ph RGBA. 0 ok; 1 when exclusions are set but the windows cannot be listed,
// in which case nothing may be handed over; 2 when they are not where they were before the picture.
static int black_out_excluded(uint8_t *buf, int64_t pw, int64_t ph, int64_t x, int64_t y, int64_t w, int64_t h) {
    if (g_excl_lost) return 1;
    if (g_nexcl == 0) return 0;
    static AWin wins[MAX_AWIN];
    int n = all_windows(wins, MAX_AWIN);
    if (n < 0) return 1;
    // On GNOME the list has to be the one of the moment the picture was taken.
    int shell = !g_screencopy && g_shell.here;
    if (shell && (g_still <= 0 || g_shell.serial != g_still || g_shell.look != g_look || g_shell.pictures)) {
        if (dbg()) fprintf(stderr, "redeye: the windows moved while the picture was taken\n");
        return 1;
    }
    if (!shell && never_look(wins, n) != g_never) {
        if (dbg()) fprintf(stderr, "redeye: the windows moved while the picture was taken\n");
        return 2;
    }
    double sx = (double)pw / (double)w, sy = (double)ph / (double)h;
    for (int i = 0; i < n; i++) {
        if (!kept_back(&wins[i])) continue;
        if (wins[i].astray) {
            if (dbg()) fprintf(stderr, "redeye: a window of %s is not where the desktop says\n", wins[i].app[0] ? wins[i].app : "an unknown app");
            return 1;
        }
        // A little wider than the window, for its border and rounding.
        int64_t x0 = (int64_t)floor((double)(wins[i].x - 4 - x) * sx), y0 = (int64_t)floor((double)(wins[i].y - 4 - y) * sy);
        int64_t x1 = (int64_t)ceil((double)(wins[i].x + wins[i].w + 4 - x) * sx), y1 = (int64_t)ceil((double)(wins[i].y + wins[i].h + 4 - y) * sy);
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > pw) x1 = pw;
        if (y1 > ph) y1 = ph;
        for (int64_t row = y0; row < y1; row++) {
            uint8_t *p = buf + ((size_t)row * (size_t)pw + (size_t)x0) * 4;
            for (int64_t col = x0; col < x1; col++, p += 4) { p[0] = 0; p[1] = 0; p[2] = 0; p[3] = 255; }
        }
    }
    return 0;
}

// id \t app \t title \t x \t y \t w \t h, one window per line, front to back. Returns the
// length, or -1 when it does not fit. Without `titles` they stay empty, and GNOME is not asked for them.
int64_t redeye_window_list(uint8_t *out, size_t cap, int32_t titles) {
    if (ensure()) return 0;
    static AWin wins[MAX_AWIN];
    g_titles = titles != 0;
    int n = all_windows(wins, MAX_AWIN);
    g_titles = 0;
    size_t at = 0;
    for (int i = 0; i < n; i++) {
        if (wins[i].popup || (g_nexcl > 0 && !wins[i].app[0])) continue;
        char line[512];
        int len = snprintf(line, sizeof line, "%u\t%s\t%s\t%ld\t%ld\t%ld\t%ld\n", wins[i].id, wins[i].app, titles ? wins[i].title : "",
                           (long)wins[i].x, (long)wins[i].y, (long)wins[i].w, (long)wins[i].h);
        if (len <= 0 || (size_t)len >= sizeof line) continue;
        if (at + (size_t)len > cap) return -1;
        memcpy(out + at, line, (size_t)len);
        at += (size_t)len;
    }
    return (int64_t)at;
}

static void te_buffer(void *d, struct hyprland_toplevel_export_frame_v1 *f, uint32_t format, uint32_t w, uint32_t h, uint32_t stride) {
    (void)f;
    Shot *s = d;
    if (!s->have_buffer) { s->format = format; s->w = w; s->h = h; s->stride = stride; s->have_buffer = 1; }
}
static void te_damage(void *d, struct hyprland_toplevel_export_frame_v1 *f, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    (void)d; (void)f; (void)x; (void)y; (void)w; (void)h;
}
static void te_flags(void *d, struct hyprland_toplevel_export_frame_v1 *f, uint32_t flags) { (void)f; ((Shot *)d)->flags = flags; }
static void te_ready(void *d, struct hyprland_toplevel_export_frame_v1 *f, uint32_t hi, uint32_t lo, uint32_t ns) {
    (void)f; (void)hi; (void)lo; (void)ns; ((Shot *)d)->done = 1;
}
static void te_failed(void *d, struct hyprland_toplevel_export_frame_v1 *f) { (void)f; ((Shot *)d)->failed = 1; }
static void te_dmabuf(void *d, struct hyprland_toplevel_export_frame_v1 *f, uint32_t format, uint32_t w, uint32_t h) {
    (void)d; (void)f; (void)format; (void)w; (void)h;
}
static void te_buffer_done(void *d, struct hyprland_toplevel_export_frame_v1 *f) {
    Shot *s = d;
    if (shot_make_buffer(s)) hyprland_toplevel_export_frame_v1_copy(f, s->buffer, 1);
}
static const struct hyprland_toplevel_export_frame_v1_listener te_listener = {
    te_buffer, te_damage, te_flags, te_ready, te_failed, te_dmabuf, te_buffer_done,
};

// One window by its id. 0 ok, 5 no such window (or one that is never captured); otherwise the
// codes of redeye_grab.
//
// Hyprland (hyprland-toplevel-export) and sway from 1.12 (ext-image-copy-capture) hand over the window on
// its own: nothing in front of it is in the picture. Not while the session is locked, though. When that does
// not work there is no picture (10). KDE and GNOME have no such thing: there the window's rectangle is taken
// from its display, with whatever is in front of it (excluded apps are still blacked out).
int32_t redeye_grab_window(uint8_t *buf, size_t len, uint32_t id, uint32_t *out_w, uint32_t *out_h) {
    if (ensure()) return 1;
    static AWin wins[MAX_AWIN];
    int n = all_windows(wins, MAX_AWIN);
    AWin *win = NULL;
    for (int i = 0; i < n && !win; i++) if (wins[i].id == id && !wins[i].popup) win = &wins[i];
    if (!win || kept_back(win)) return 5;
    int64_t mx = win->x + win->w / 2, my = win->y + win->h / 2;
    for (int i = 0; i < rl_nout; i++) {
        RlOutput *c = &rl_out[i];
        if (mx >= c->lx && mx < c->lx + c->lw && my >= c->ly && my < c->ly + c->lh) rl_last_output = i;
    }
    // A locked session shows its lock screen, and that is all a capture may give: the export
    // would hand over the window behind the lock, so it is not used then.
    int locked = 0;
    char *lk = hypr_request("j/locked");
    if (lk) { locked = js_true(js_get(lk, "locked")); free(lk); }
    if (g_toplevel_export && !locked && !getenv("REDEYE_NO_TOPLEVEL_EXPORT")) {
        Shot s = {0};
        struct hyprland_toplevel_export_frame_v1 *f = hyprland_toplevel_export_manager_v1_capture_toplevel(g_toplevel_export, 0, id);
        hyprland_toplevel_export_frame_v1_add_listener(f, &te_listener, &s);
        int rc = shot_wait(&s);
        if (rc == 0 && !format_known(s.format)) rc = 1;
        if (rc == 0 && (size_t)s.w * (size_t)s.h * 4 > len) rc = 4;
        if (rc == 0) {
            shot_rgba(&s, 0, 0, s.w, s.h, buf);
            *out_w = s.w; *out_h = s.h;
        }
        shot_free(&s);
        hyprland_toplevel_export_frame_v1_destroy(f);
        wl_display_flush(rl_dpy);
        if (rc == 0 || rc == 4) return rc;
        if (dbg()) fprintf(stderr, "redeye: window export gave code %d\n", rc);
    } else if (g_ext_window && g_ext_list && g_ext_copy && !locked && win->ext[0]) {
        Upright up = {0};
        int rc = grab_toplevel(win->ext, &up);
        if (rc == 0 && (size_t)up.w * (size_t)up.h * 4 > len) rc = 4;
        if (rc == 0) { memcpy(buf, up.px, (size_t)up.w * (size_t)up.h * 4); *out_w = (uint32_t)up.w; *out_h = (uint32_t)up.h; }
        free(up.px);
        if (rc == 0 || rc == 4) return rc;
        if (dbg()) fprintf(stderr, "redeye: the capture of one window gave code %d\n", rc);
    }
    if (g_screencopy) return 10;
    return redeye_grab(buf, len, win->x, win->y, win->w, win->h, out_w, out_h);
}

// ---------------------------------------------------------------------------------------------
// Windows without layer-shell

static void plain_configure(void *d, struct xdg_surface *xs, uint32_t serial) {
    RlPlain *p = d;
    xdg_surface_ack_configure(xs, serial);
    p->sized(p, p->w, p->h);
}
static const struct xdg_surface_listener plain_xs_listener = { plain_configure };
static void plain_size(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *states) {
    (void)t; (void)states;
    RlPlain *p = d;
    if (w > 0 && h > 0) { p->w = w; p->h = h; }
}
static void plain_closed(void *d, struct xdg_toplevel *t) { (void)t; ((RlPlain *)d)->closed(d); }
static void plain_bounds(void *d, struct xdg_toplevel *t, int32_t w, int32_t h) { (void)d; (void)t; (void)w; (void)h; }
static void plain_caps(void *d, struct xdg_toplevel *t, struct wl_array *caps) { (void)d; (void)t; (void)caps; }
static const struct xdg_toplevel_listener plain_top_listener = { plain_size, plain_closed, plain_bounds, plain_caps };

void rl_plain_open(RlPlain *p, struct wl_surface *surf, const char *title, int w, int h, struct wl_output *full, int quiet,
                   void (*sized)(RlPlain *p, int w, int h), void (*closed)(RlPlain *p)) {
    *p = (RlPlain){ .w = w, .h = h, .sized = sized, .closed = closed };
    p->xs = xdg_wm_base_get_xdg_surface(rl_wm_base, surf);
    xdg_surface_add_listener(p->xs, &plain_xs_listener, p);
    p->top = xdg_surface_get_toplevel(p->xs);
    xdg_toplevel_add_listener(p->top, &plain_top_listener, p);
    xdg_toplevel_set_title(p->top, title);
    xdg_toplevel_set_app_id(p->top, "org.arenzana.redeye");
    if (full) xdg_toplevel_set_fullscreen(p->top, full);
    else { xdg_toplevel_set_min_size(p->top, w, h); xdg_toplevel_set_max_size(p->top, w, h); }
    const char *token = rl_activation && rl_layer_shell == NULL && !quiet ? rl_activation_token() : NULL;
    if (token) xdg_activation_v1_activate(rl_activation, token, surf);
    wl_surface_commit(surf);   // without a buffer: asks for the first configure
}
void rl_plain_size(RlPlain *p, int w, int h) {
    p->w = w; p->h = h;
    xdg_toplevel_set_max_size(p->top, w, h);
    xdg_toplevel_set_min_size(p->top, w, h);
}
void rl_plain_close(RlPlain *p) {
    if (p->top) xdg_toplevel_destroy(p->top);
    if (p->xs) xdg_surface_destroy(p->xs);
    memset(p, 0, sizeof *p);
}
int rl_screen_copy(void) { return capture_way() != CAP_PORTAL; }
int rl_wlroots(void) { return g_screencopy != NULL; }

// ---------------------------------------------------------------------------------------------
// The overlay: a layer-shell surface over one output (a full-screen window where there is no
// layer-shell), showing the frozen frame

#define LOUPE 132.0
#define ZOOM 8.0
#define NBUF 3

typedef struct { struct wl_buffer *buf; void *data; size_t size; int busy; cairo_surface_t *cs; } OvBuf;

static struct {
    int open, configured, closed;
    RlOutput *out;
    struct wl_surface *surf;
    struct zwlr_layer_surface_v1 *layer;
    RlPlain plain;
    struct wp_viewport *viewport;
    struct wl_callback *frame_cb;
    uint32_t pw, ph;          // buffer size in pixels (the frozen frame's size)
    int32_t lw, lh;           // surface size in logical points
    cairo_surface_t *frame;   // the frozen frame as a cairo image
    uint8_t *frame_px;
    OvBuf bufs[NBUF];
    // What to draw.
    int64_t hx, hy, hw, hh, label_w, label_h;
    double cx, cy;
    int dirty;
    // Input.
    double px, py;
    int down;
    RedeyeEvent queue[256];
    int qhead, qtail;
    int script_step;
} ov;

static void ov_push(uint32_t kind, uint32_t key, double x, double y) {
    int next = (ov.qtail + 1) % 256;
    if (next == ov.qhead) ov.qhead = (ov.qhead + 1) % 256;   // full: drop the oldest
    ov.queue[ov.qtail] = (RedeyeEvent){ kind, key, x, y };
    ov.qtail = next;
}

// A dark rounded label. `anchor` 1: x is the left edge; 2: x is the center. Kept on screen.
// The text in the current language (platform/common/strings.c); English is the key.
#define T(english) redeye_tr(english)
// Chinese is drawn with the Simplified Chinese shapes of whatever CJK font the system has.
static void lay_language(PangoLayout *lay) {
    if (!strcmp(redeye_lang(), "zh")) pango_context_set_language(pango_layout_get_context(lay), pango_language_from_string("zh-cn"));
}
// Shown at the top of the next overlay. Empty for an ordinary shot.
static char g_note[256];
void redeye_overlay_note(const uint8_t *text, size_t n) {
    if (n >= sizeof g_note) n = 0;
    memcpy(g_note, text, n);
    g_note[n] = 0;
}
static int chip_markup;     // the text of the next chip is Pango markup

static void chip(cairo_t *cr, const char *text, double x, double y, const char *font, double size, double pad_x, double pad_y,
                 double radius, double r, double g, double b, int anchor) {
    PangoLayout *lay = pango_cairo_create_layout(cr);
    lay_language(lay);
    PangoFontDescription *fd = pango_font_description_from_string(font);
    pango_font_description_set_absolute_size(fd, size * PANGO_SCALE);
    pango_layout_set_font_description(lay, fd);
    if (chip_markup) pango_layout_set_markup(lay, text, -1); else pango_layout_set_text(lay, text, -1);
    int tw, th;
    pango_layout_get_pixel_size(lay, &tw, &th);
    // A long line (the hints in German or French on a small display) is set smaller to fit.
    while (tw + pad_x * 2 > ov.lw - 8 && size > 8) {
        size -= 0.5;
        pango_font_description_set_absolute_size(fd, size * PANGO_SCALE);
        pango_layout_set_font_description(lay, fd);
        pango_layout_get_pixel_size(lay, &tw, &th);
    }
    double bw = tw + pad_x * 2, bh = th + pad_y * 2;
    if (anchor == 2) x -= bw / 2;
    if (x + bw > ov.lw - 4) x = ov.lw - 4 - bw;
    if (x < 4) x = 4;
    if (y < 4) y = 4;
    if (y + bh > ov.lh - 4) y = ov.lh - 4 - bh;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + bw - radius, y + radius, radius, -1.5708, 0);
    cairo_arc(cr, x + bw - radius, y + bh - radius, radius, 0, 1.5708);
    cairo_arc(cr, x + radius, y + bh - radius, radius, 1.5708, 3.14159);
    cairo_arc(cr, x + radius, y + radius, radius, 3.14159, 4.71239);
    cairo_close_path(cr);
    cairo_set_source_rgb(cr, 0.063, 0.067, 0.078);
    cairo_fill(cr);
    cairo_set_source_rgb(cr, r, g, b);
    cairo_move_to(cr, x + pad_x, y + pad_y);
    pango_cairo_show_layout(cr, lay);
    pango_font_description_free(fd);
    g_object_unref(lay);
}

// ---------------------------------------------------------------------------------------------
// The agent request card: who is asking for a screenshot, what they want and why, drawn next to
// the pointer while the person picks. What the agent says about itself is labeled as said; what
// Redeye found out by looking at the calling process is labeled as seen.

static char rq_agent[128], rq_want[400], rq_reason[600], rq_session[200];
static void rq_copy(char *dst, size_t cap, const uint8_t *p, size_t n) {
    if (!p) n = 0;
    if (n >= cap) n = cap - 1;
    memcpy(dst, p, n);
    dst[n] = 0;
    // A cut can land inside a UTF-8 character: drop the broken tail. Anything still invalid is
    // not shown at all.
    for (int i = 0; i < 4 && n > 0 && !g_utf8_validate(dst, -1, NULL); i++) dst[--n] = 0;
    if (!g_utf8_validate(dst, -1, NULL)) dst[0] = 0;
}
// Called before the overlay opens. All empty: an ordinary capture, no card.
void redeye_overlay_request(const uint8_t *a, size_t an, const uint8_t *w, size_t wn,
                            const uint8_t *r, size_t rn, const uint8_t *s, size_t sn) {
    rq_copy(rq_agent, sizeof rq_agent, a, an);
    rq_copy(rq_want, sizeof rq_want, w, wn);
    rq_copy(rq_reason, sizeof rq_reason, r, rn);
    rq_copy(rq_session, sizeof rq_session, s, sn);
}
static int rq_active(void) { return rq_agent[0] || rq_want[0] || rq_reason[0] || rq_session[0]; }

// The chain of programs that started this one, nearest first, up to the login session.
static void caller_chain(char *out, size_t cap) {
    out[0] = 0;
    size_t n = 0;
    char last[64] = "";
    pid_t pid = getppid();
    for (int i = 0; i < 8 && pid > 1; i++) {
        char path[64], name[64] = "", stat[512];
        snprintf(path, sizeof path, "/proc/%d/comm", (int)pid);
        FILE *f = fopen(path, "r");
        if (f) { if (fgets(name, sizeof name, f)) name[strcspn(name, "\n")] = 0; fclose(f); }
        snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
        f = fopen(path, "r");
        if (!f) break;
        size_t got = fread(stat, 1, sizeof stat - 1, f);
        fclose(f);
        stat[got] = 0;
        // The parent pid is the second field after the name, which ends at the last ")".
        char *close_paren = strrchr(stat, ')');
        int ppid = 0;
        if (!close_paren || sscanf(close_paren + 1, " %*c %d", &ppid) != 1) break;
        if (name[0] && strcmp(name, last) != 0 && g_utf8_validate(name, -1, NULL)) {
            int w = snprintf(out + n, cap - n, "%s%s", n ? "  \u2039  " : "", name);
            if (w < 0 || (size_t)w >= cap - n) { out[n] = 0; break; }
            n += (size_t)w;
            snprintf(last, sizeof last, "%s", name);
        }
        pid = (pid_t)ppid;
    }
    if (!out[0]) snprintf(out, cap, "%s", T("unknown"));
}
static void caller_folder(char *out, size_t cap) {
    char buf[4096];
    out[0] = 0;
    if (!getcwd(buf, sizeof buf)) return;
    const char *h = getenv("HOME");
    size_t hl = h ? strlen(h) : 0;
    if (hl > 1 && !strncmp(buf, h, hl) && (buf[hl] == '/' || buf[hl] == 0)) snprintf(out, cap, "~%s", buf + hl);
    else snprintf(out, cap, "%s", buf);
}
// "chain\nfolder" for the log. Returns the length, or -1 when it does not fit.
int64_t redeye_caller(uint8_t *out, size_t cap) {
    char chain[600], folder[4100], both[4800];
    caller_chain(chain, sizeof chain);
    caller_folder(folder, sizeof folder);
    int n = snprintf(both, sizeof both, "%s\n%s", chain, folder);
    if (n < 0 || (size_t)n > cap || (size_t)n >= sizeof both) return -1;
    memcpy(out, both, (size_t)n);
    return n;
}

#define RQ_W 340.0
#define RQ_PAD 16.0
static void rq_color(cairo_t *cr, uint32_t c) {
    cairo_set_source_rgb(cr, ((c >> 16) & 0xFF) / 255.0, ((c >> 8) & 0xFF) / 255.0, (c & 0xFF) / 255.0);
}
// One piece of card text at x,y, at most `max_lines` lines of width w. Returns its height.
static double rq_text(cairo_t *cr, int draw, const char *str, double x, double y, double w, const char *family, double size,
                      PangoWeight weight, uint32_t color, int max_lines, int middle) {
    PangoLayout *lay = pango_cairo_create_layout(cr);
    lay_language(lay);
    PangoFontDescription *fd = pango_font_description_new();
    pango_font_description_set_family(fd, family);
    pango_font_description_set_absolute_size(fd, size * PANGO_SCALE);
    pango_font_description_set_weight(fd, weight);
    pango_layout_set_font_description(lay, fd);
    pango_layout_set_width(lay, (int)(w * PANGO_SCALE));
    pango_layout_set_wrap(lay, PANGO_WRAP_WORD_CHAR);
    pango_layout_set_height(lay, -max_lines);
    pango_layout_set_ellipsize(lay, middle ? PANGO_ELLIPSIZE_MIDDLE : PANGO_ELLIPSIZE_END);
    pango_layout_set_spacing(lay, 2 * PANGO_SCALE);
    pango_layout_set_text(lay, str, -1);
    int tw, th;
    pango_layout_get_pixel_size(lay, &tw, &th);
    if (draw) {
        rq_color(cr, color);
        cairo_move_to(cr, x, y);
        pango_cairo_show_layout(cr, lay);
    }
    pango_font_description_free(fd);
    g_object_unref(lay);
    return th;
}
// Lays the card out with its corner at ox,oy; draws it when `draw` is set. Returns the height.
static const char *rq_footer;   // the last line; NULL for the picker's
static int rq_seen;             // the picker showed the card in this process
static double rq_card(cairo_t *cr, double ox, double oy, int draw) {
    const uint32_t white = 0xFFFFFF, soft = 0xB8BDC7, dim = 0x80858F, red = 0xFF5A5F, line = 0x2A2D33;
    const char *sans = "Inter, sans-serif", *mono = "JetBrains Mono, JetBrainsMono Nerd Font, monospace";
    double inner = RQ_W - 2 * RQ_PAD, x = ox + RQ_PAD, y = oy + RQ_PAD;
    char buf[700];
    y += rq_text(cr, draw, T("SCREENSHOT REQUEST"), x, y, inner, sans, 10, PANGO_WEIGHT_SEMIBOLD, red, 1, 1) + 6;
    // The sentence is shared with the Mac, whose placeholder for the name is %@.
    const char *wants = T("%@ wants to see"), *slot = strstr(wants, "%@");
    const char *who = rq_agent[0] ? rq_agent : T("A program");
    if (slot) snprintf(buf, sizeof buf, "%.*s%s%s", (int)(slot - wants), wants, who, slot + 2);
    else snprintf(buf, sizeof buf, "%s", wants);
    y += rq_text(cr, draw, buf, x, y, inner, sans, 13, PANGO_WEIGHT_NORMAL, soft, 2, 0) + 3;
    y += rq_text(cr, draw, rq_want[0] ? rq_want : T("part of your screen (it did not say what)"), x, y, inner, sans, 15,
                 PANGO_WEIGHT_SEMIBOLD, white, 3, 0) + 12;
    y += rq_text(cr, draw, T("Why"), x, y, inner, sans, 11, PANGO_WEIGHT_MEDIUM, dim, 1, 1) + 3;
    y += rq_text(cr, draw, rq_reason[0] ? rq_reason : T("No reason given"), x, y, inner, sans, 13, PANGO_WEIGHT_NORMAL,
                 rq_reason[0] ? white : soft, 4, 0) + 12;
    if (draw) { rq_color(cr, line); cairo_rectangle(cr, x, y, inner, 1); cairo_fill(cr); }
    y += 11;
    char chain[600], folder[4100];
    caller_chain(chain, sizeof chain);
    caller_folder(folder, sizeof folder);
    const char *rows[3][2] = { { T("Started by"), chain }, { T("Folder"), folder }, { T("Session"), rq_session[0] ? rq_session : T("not given") } };
    // The label column is as wide as the longest label in this language.
    double col = 0;
    for (int i = 0; i < 3; i++) {
        PangoLayout *lay = pango_cairo_create_layout(cr);
        lay_language(lay);
        PangoFontDescription *fd = pango_font_description_from_string(sans);
        pango_font_description_set_absolute_size(fd, 11 * PANGO_SCALE);
        pango_layout_set_font_description(lay, fd);
        pango_layout_set_text(lay, rows[i][0], -1);
        int lw, lh;
        pango_layout_get_pixel_size(lay, &lw, &lh);
        if (lw > col) col = lw;
        pango_font_description_free(fd);
        g_object_unref(lay);
    }
    col = col < 62 ? 74 : (col > inner / 2 ? inner / 2 : col + 12);
    for (int i = 0; i < 3; i++) {
        rq_text(cr, draw, rows[i][0], x, y, col, sans, 11, PANGO_WEIGHT_NORMAL, dim, 1, 1);
        y += rq_text(cr, draw, rows[i][1], x + col + 4, y, inner - col - 4, mono, 11, PANGO_WEIGHT_NORMAL, soft, 1, 1) + 5;
    }
    y += 3;
    y += rq_text(cr, draw, T("Agent, request and session are what it says. Started by and folder are what Redeye sees."), x, y, inner,
                 sans, 10, PANGO_WEIGHT_NORMAL, dim, 3, 0) + 12;
    if (draw) { rq_color(cr, line); cairo_rectangle(cr, x, y, inner, 1); cairo_fill(cr); }
    y += 10;
    y += rq_text(cr, draw, rq_footer ? rq_footer : T("Drag or click to share only that.  Esc to refuse."), x, y, inner, sans, 12, PANGO_WEIGHT_MEDIUM, white, 2, 0) + RQ_PAD;
    return y - oy;
}
static void rq_box(cairo_t *cr, double x, double y, double h) {
    double r = 10;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + RQ_W - r, y + r, r, -1.5708, 0);
    cairo_arc(cr, x + RQ_W - r, y + h - r, r, 0, 1.5708);
    cairo_arc(cr, x + r, y + h - r, r, 1.5708, 3.14159);
    cairo_arc(cr, x + r, y + r, r, 3.14159, 4.71239);
    cairo_close_path(cr);
    cairo_set_source_rgba(cr, 0.09, 0.098, 0.11, 0.98);
    cairo_fill_preserve(cr);
    cairo_set_source_rgb(cr, 0.227, 0.243, 0.275);
    cairo_set_line_width(cr, 1);
    cairo_stroke(cr);
    rq_card(cr, x, y, 1);
}
// Draws the card beside the pointer: on the side the magnifier is not using, kept on screen.
static void rq_draw(cairo_t *cr, double bw, double bh, double px, double py, int loupe_right) {
    if (!rq_active()) return;
    double h = rq_card(cr, 0, 0, 0);
    double x = loupe_right ? px - 24 - RQ_W : px + 24;
    if (x < 8) x = px + 24;
    if (x + RQ_W > bw - 8) x = px - 24 - RQ_W;
    if (x < 8) x = 8;
    double y = py + 24;
    if (y + h > bh - 8) y = py - 24 - h;
    if (y < 8) y = 8;
    rq_box(cr, x, y, h);
}
// For the confirm step (ui_linux.c): whether a request is in progress, whether the picker
// already showed its card, and the card on its own with another last line.
int rl_request_active(void) { return rq_active(); }
int rl_request_seen(void) { return rq_seen; }
double rl_request_card(cairo_t *cr, double x, double y, int draw, const char *footer) {
    const char *before = rq_footer;
    rq_footer = footer;
    double h = rq_card(cr, 0, 0, 0);
    if (draw) rq_box(cr, x + 0.5, y + 0.5, h);
    rq_footer = before;
    return h;
}
// Test aid: the card alone, as a PNG.
int32_t redeye_request_snapshot(const uint8_t *path, size_t n) {
    if (n == 0 || n >= 4096) return 1;
    char p[4096];
    memcpy(p, path, n); p[n] = 0;
    cairo_surface_t *probe = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    cairo_t *pc = cairo_create(probe);
    double h = rq_card(pc, 0, 0, 0);
    cairo_destroy(pc); cairo_surface_destroy(probe);
    double bw = RQ_W + 32 + 48, bh = h + 32 + 48;
    cairo_surface_t *cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)(bw * 2), (int)(bh * 2));
    cairo_t *cr = cairo_create(cs);
    cairo_scale(cr, 2, 2);
    cairo_set_source_rgb(cr, 0.36, 0.38, 0.42);
    cairo_paint(cr);
    rq_draw(cr, bw, bh, 8, 0, 0);
    cairo_destroy(cr);
    cairo_status_t st = cairo_surface_write_to_png(cs, p);
    cairo_surface_destroy(cs);
    return st == CAIRO_STATUS_SUCCESS ? 0 : 1;
}

static void ov_paint(cairo_t *cr) {
    double sx = (double)ov.pw / (double)ov.lw, sy = (double)ov.ph / (double)ov.lh;   // pixels per point
    // The frozen frame, pixel for pixel.
    cairo_identity_matrix(cr);
    cairo_set_source_surface(cr, ov.frame, 0, 0);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    cairo_scale(cr, sx, sy);

    // Dim everything outside the selection.
    int has_hole = ov.hw > 0 && ov.hh > 0;
    cairo_rectangle(cr, 0, 0, ov.lw, ov.lh);
    if (has_hole) {
        cairo_rectangle(cr, (double)ov.hx, (double)ov.hy, (double)ov.hw, (double)ov.hh);
        cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
    }
    cairo_set_source_rgba(cr, 0.031, 0.035, 0.043, has_hole ? 0.6 : 0.3);
    cairo_fill(cr);
    cairo_set_fill_rule(cr, CAIRO_FILL_RULE_WINDING);

    if (has_hole) {
        cairo_set_source_rgb(cr, 1.0, 0.353, 0.373);
        cairo_set_line_width(cr, 1.5);
        cairo_rectangle(cr, (double)ov.hx - 0.75, (double)ov.hy - 0.75, (double)ov.hw + 1.5, (double)ov.hh + 1.5);
        cairo_stroke(cr);
        char text[64];
        snprintf(text, sizeof text, "%ld \u00d7 %ld", (long)ov.label_w, (long)ov.label_h);
        chip(cr, text, (double)ov.hx, (double)ov.hy - 30, "monospace", 12, 9, 5, 4, 1, 1, 1, 1);
    }

    // Loupe: the frame around the pointer, eight times larger, unsmoothed.
    int loupe_right = 1;
    if (ov.cx >= 0) {
        double cx = ov.cx, cy = ov.cy;
        double lx = cx + 24, ly = cy + 24;
        if (lx + LOUPE > ov.lw - 8) { lx = cx - 24 - LOUPE; loupe_right = 0; }
        if (ly + LOUPE + 34 > ov.lh - 8) ly = cy - 24 - LOUPE - 34;
        double mx = lx + LOUPE / 2, my = ly + LOUPE / 2;
        cairo_save(cr);
        cairo_arc(cr, mx, my, LOUPE / 2, 0, 6.28319);
        cairo_clip(cr);
        cairo_translate(cr, mx, my);
        cairo_scale(cr, ZOOM, ZOOM);
        cairo_translate(cr, -cx, -cy);
        cairo_scale(cr, 1.0 / sx, 1.0 / sy);
        cairo_set_source_surface(cr, ov.frame, 0, 0);
        cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_NEAREST);
        cairo_paint(cr);
        cairo_restore(cr);
        cairo_set_source_rgb(cr, 1, 1, 1);
        cairo_set_line_width(cr, 2);
        cairo_arc(cr, mx, my, LOUPE / 2, 0, 6.28319);
        cairo_stroke(cr);
        cairo_set_source_rgb(cr, 1.0, 0.353, 0.373);
        cairo_set_line_width(cr, 1.5);
        cairo_rectangle(cr, mx - ZOOM / 2, my - ZOOM / 2, ZOOM, ZOOM);
        cairo_stroke(cr);
        char text[64];
        snprintf(text, sizeof text, "%ld, %ld", (long)cx, (long)cy);
        chip(cr, text, lx, ly + LOUPE + 8, "monospace", 12, 9, 5, 4, 1, 1, 1, 1);
    }

    // An agent asked for this shot: say who, what and why, next to the pointer (which is tracked
    // from the input even when the magnifier is off), on the side the magnifier does not use.
    if (rq_active()) {
        double px = ov.cx >= 0 ? ov.cx : ov.px, py = ov.cx >= 0 ? ov.cy : ov.py;
        if (ov.cx < 0) loupe_right = px + 24 + LOUPE <= ov.lw - 8;
        rq_draw(cr, ov.lw, ov.lh, px, py, loupe_right);
    }

    // What this pick is for, when it is not an ordinary shot.
    if (g_note[0]) {
        char line[300];
        snprintf(line, sizeof line, "<span foreground=\"#FF5A5F\">\u25A0</span>  %s", g_note);
        chip_markup = 1;
        chip(cr, line, ov.lw / 2.0, 48, "sans bold", 15, 18, 11, 9, 1, 1, 1, 2);
        chip_markup = 0;
    }

    // Key hints.
    chip(cr, T("Drag an area     Click a window     Space  whole screen     Esc or right click  cancel"),
         ov.lw / 2.0, ov.lh - 28 - 38, "sans", 13, 18, 10, 8, 0.835, 0.843, 0.863, 2);
}

static void buf_release(void *d, struct wl_buffer *b) { (void)b; ((OvBuf *)d)->busy = 0; }
static const struct wl_buffer_listener buf_listener = { buf_release };

static OvBuf *ov_buffer(void) {
    for (int i = 0; i < NBUF; i++) {
        OvBuf *b = &ov.bufs[i];
        if (b->busy) continue;
        if (!b->buf) {
            b->size = (size_t)ov.pw * ov.ph * 4;
            int fd = shm_file(b->size);
            if (fd < 0) return NULL;
            b->data = mmap(NULL, b->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            if (b->data == MAP_FAILED) { b->data = NULL; close(fd); return NULL; }
            struct wl_shm_pool *pool = wl_shm_create_pool(rl_shm, fd, (int32_t)b->size);
            b->buf = wl_shm_pool_create_buffer(pool, 0, (int32_t)ov.pw, (int32_t)ov.ph, (int32_t)ov.pw * 4, WL_SHM_FORMAT_XRGB8888);
            wl_shm_pool_destroy(pool);
            close(fd);
            wl_buffer_add_listener(b->buf, &buf_listener, b);
            b->cs = cairo_image_surface_create_for_data(b->data, CAIRO_FORMAT_RGB24, (int)ov.pw, (int)ov.ph, (int)ov.pw * 4);
        }
        return b;
    }
    return NULL;
}

static void ov_frame_done(void *d, struct wl_callback *cb, uint32_t t);
static const struct wl_callback_listener frame_listener = { ov_frame_done };

// Draws and commits now, unless the compositor has not shown the last frame yet.
static void ov_draw(void) {
    if (!ov.open || !ov.configured) return;
    if (ov.frame_cb) { ov.dirty = 1; return; }
    OvBuf *b = ov_buffer();
    if (!b) { ov.dirty = 1; return; }
    cairo_t *cr = cairo_create(b->cs);
    ov_paint(cr);
    cairo_destroy(cr);
    cairo_surface_flush(b->cs);
    b->busy = 1;
    ov.dirty = 0;
    wl_surface_attach(ov.surf, b->buf, 0, 0);
    wl_surface_damage_buffer(ov.surf, 0, 0, (int32_t)ov.pw, (int32_t)ov.ph);
    ov.frame_cb = wl_surface_frame(ov.surf);
    wl_callback_add_listener(ov.frame_cb, &frame_listener, NULL);
    wl_surface_commit(ov.surf);
    wl_display_flush(rl_dpy);
}
static void ov_frame_done(void *d, struct wl_callback *cb, uint32_t t) {
    (void)d; (void)t;
    wl_callback_destroy(cb);
    ov.frame_cb = NULL;
    if (ov.dirty) ov_draw();
}

static void layer_configure(void *d, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h) {
    (void)d;
    zwlr_layer_surface_v1_ack_configure(l, serial);
    // The display changed under the pick: the frozen picture is not of it any more.
    if (ov.configured && w > 0 && h > 0 && ((int32_t)w != ov.lw || (int32_t)h != ov.lh)) ov.closed = 1;
    if (w > 0 && h > 0) { ov.lw = (int32_t)w; ov.lh = (int32_t)h; }
    if (ov.viewport) wp_viewport_set_destination(ov.viewport, ov.lw, ov.lh);
    if (dbg()) fprintf(stderr, "redeye: overlay configured %ux%u\n", w, h);
    ov.configured = 1;
}
static void layer_closed(void *d, struct zwlr_layer_surface_v1 *l) { (void)d; (void)l; ov.closed = 1; }
static void ov_sized(RlPlain *p, int w, int h) {
    (void)p;
    if (ov.configured && w == ov.lw && h == ov.lh) return;
    ov.lw = w; ov.lh = h;
    if (ov.viewport) wp_viewport_set_destination(ov.viewport, w, h);
    if (dbg()) fprintf(stderr, "redeye: overlay window %dx%d\n", w, h);
    ov.configured = 1;
    if (ov.surf && ov.frame_cb) ov.dirty = 1;
}
static void ov_closed(RlPlain *p) { (void)p; ov.closed = 1; }
static const struct zwlr_layer_surface_v1_listener layer_listener = { layer_configure, layer_closed };

// ---------------------------------------------------------------------------------------------
// Input: one pointer and one keyboard for the process, routed to whichever of our surfaces has
// the focus (the capture overlay here; Settings, the walkthrough and the preview in ui_linux.c).

typedef struct Target {
    struct Target *next;
    struct wl_surface *surf; RlPointerFn ptr; RlKeyFn key; void *ud; const char *cursor;
    RlTypedFn typed; void (*focus)(int on);
} Target;
static Target *g_targets;   // no limit: there can be any number of previews
static uint32_t g_enter_serial;
static Target *g_ptr_focus, *g_kb_focus;
static struct wl_pointer *g_pointer;
static struct wl_keyboard *g_keyboard;
static double g_px, g_py;
static struct wl_cursor_theme *g_cursor_theme;
static struct wl_surface *g_cursor_surf;

static Target *target_for(struct wl_surface *s) {
    for (Target *t = g_targets; t && s; t = t->next) if (t->surf == s) return t;
    return NULL;
}
void rl_input_add(struct wl_surface *surf, RlPointerFn ptr, RlKeyFn key, void *ud, const char *cursor) {
    Target *t = malloc(sizeof *t);
    if (!t) return;
    *t = (Target){ g_targets, surf, ptr, key, ud, cursor, NULL, NULL };
    g_targets = t;
}
void rl_input_remove(struct wl_surface *surf) {
    Target *t = target_for(surf);
    if (!t) return;
    if (g_ptr_focus == t) g_ptr_focus = NULL;
    if (g_kb_focus == t) g_kb_focus = NULL;
    for (Target **at = &g_targets; *at; at = &(*at)->next) if (*at == t) { *at = t->next; break; }
    free(t);
}

static void set_cursor(uint32_t serial, const char *name) {
    if (!g_pointer) return;
    if (!*name) { wl_pointer_set_cursor(g_pointer, serial, NULL, 0, 0); return; }   // hidden
    if (!g_cursor_theme) {
        const char *size_env = getenv("XCURSOR_SIZE");
        int csize = size_env ? atoi(size_env) : 24;
        g_cursor_theme = wl_cursor_theme_load(getenv("XCURSOR_THEME"), csize > 0 ? csize : 24, rl_shm);
        if (g_cursor_theme) g_cursor_surf = wl_compositor_create_surface(rl_comp);
    }
    if (!g_cursor_theme || !g_cursor_surf) return;
    struct wl_cursor *c = wl_cursor_theme_get_cursor(g_cursor_theme, name);
    if (!c) c = wl_cursor_theme_get_cursor(g_cursor_theme, "default");
    if (!c) c = wl_cursor_theme_get_cursor(g_cursor_theme, "left_ptr");
    if (!c) return;
    struct wl_cursor_image *img = c->images[0];
    wl_pointer_set_cursor(g_pointer, serial, g_cursor_surf, (int32_t)img->hotspot_x, (int32_t)img->hotspot_y);
    wl_surface_attach(g_cursor_surf, wl_cursor_image_get_buffer(img), 0, 0);
    wl_surface_damage(g_cursor_surf, 0, 0, (int32_t)img->width, (int32_t)img->height);
    wl_surface_commit(g_cursor_surf);
}
void rl_cursor(struct wl_surface *surf, const char *name) {
    Target *t = target_for(surf);
    if (!t || (t->cursor && !strcmp(t->cursor, name))) return;
    t->cursor = name;
    if (g_ptr_focus == t) set_cursor(g_enter_serial, name);
}
static void ptr_enter(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s, wl_fixed_t x, wl_fixed_t y) {
    (void)d; (void)p;
    g_ptr_focus = target_for(s);
    g_enter_serial = serial;
    if (!g_ptr_focus) return;
    set_cursor(serial, g_ptr_focus->cursor ? g_ptr_focus->cursor : "default");
    g_px = wl_fixed_to_double(x); g_py = wl_fixed_to_double(y);
    if (dbg()) fprintf(stderr, "redeye: pointer enter %.0f,%.0f\n", g_px, g_py);
    if (g_ptr_focus->ptr) g_ptr_focus->ptr(g_ptr_focus->ud, RL_ENTER, g_px, g_py, 0, serial);
}
static void ptr_leave(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s) {
    (void)d; (void)p; (void)s;
    Target *t = g_ptr_focus;
    g_ptr_focus = NULL;
    if (t && t->ptr) t->ptr(t->ud, RL_LEAVE, g_px, g_py, 0, serial);
}
static void ptr_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
    (void)d; (void)p; (void)t;
    g_px = wl_fixed_to_double(x); g_py = wl_fixed_to_double(y);
    if (g_ptr_focus && g_ptr_focus->ptr) g_ptr_focus->ptr(g_ptr_focus->ud, RL_MOTION, g_px, g_py, 0, 0);
}
static void ptr_button(void *d, struct wl_pointer *p, uint32_t serial, uint32_t t, uint32_t button, uint32_t state) {
    (void)d; (void)p; (void)t;
    int pressed = state == WL_POINTER_BUTTON_STATE_PRESSED;
    if (dbg()) fprintf(stderr, "redeye: button 0x%x %s at %.0f,%.0f\n", button, pressed ? "down" : "up", g_px, g_py);
    if (g_ptr_focus && g_ptr_focus->ptr) g_ptr_focus->ptr(g_ptr_focus->ud, pressed ? RL_DOWN : RL_UP, g_px, g_py, button, serial);
}
// A wheel notch arrives as 15 points on every compositor; that is a short step for a row of pictures,
// so a real wheel goes further. Touchpads stay one to one.
static int g_wheel_source;
static void ptr_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v) {
    (void)d; (void)p; (void)t;
    double by = wl_fixed_to_double(v) * (g_wheel_source ? 2.7 : 1);
    int across = a == WL_POINTER_AXIS_HORIZONTAL_SCROLL;
    if (g_ptr_focus && g_ptr_focus->ptr) g_ptr_focus->ptr(g_ptr_focus->ud, RL_WHEEL, across ? by : 0, across ? 0 : by, 0, 0);
}
static void ptr_frame(void *d, struct wl_pointer *p) { (void)d; (void)p; }
static void ptr_axis_source(void *d, struct wl_pointer *p, uint32_t s) { (void)d; (void)p; g_wheel_source = s == WL_POINTER_AXIS_SOURCE_WHEEL; }
static void ptr_axis_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) { (void)d; (void)p; (void)t; (void)a; }
static void ptr_axis_discrete(void *d, struct wl_pointer *p, uint32_t a, int32_t v) { (void)d; (void)p; (void)a; (void)v; }
static void ptr_axis_value120(void *d, struct wl_pointer *p, uint32_t a, int32_t v) { (void)d; (void)p; (void)a; (void)v; }
static void ptr_axis_direction(void *d, struct wl_pointer *p, uint32_t a, uint32_t dir) { (void)d; (void)p; (void)a; (void)dir; }
// Named fields: newer libwayland versions add events (never sent to us, the seat is bound at
// version 5) and the rest of the table stays zero.
static const struct wl_pointer_listener ptr_listener = {
    .enter = ptr_enter, .leave = ptr_leave, .motion = ptr_motion, .button = ptr_button, .axis = ptr_axis,
    .frame = ptr_frame, .axis_source = ptr_axis_source, .axis_stop = ptr_axis_stop,
    .axis_discrete = ptr_axis_discrete, .axis_value120 = ptr_axis_value120,
    .axis_relative_direction = ptr_axis_direction,
};

static struct xkb_context *g_xkb;
static struct xkb_keymap *g_keymap;
static struct xkb_state *g_xkb_state;

static struct xkb_compose_table *g_compose_table;
static struct xkb_compose_state *g_compose;
static struct { uint32_t key; xkb_keysym_t sym; uint32_t mods, ch; uint64_t at; } g_rep;   // the key held down; key 0: none
static int32_t g_rep_rate = 25, g_rep_delay = 600;

uint64_t rl_now(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}
void rl_input_typing(struct wl_surface *surf, RlTypedFn typed, void (*focus)(int on)) {
    Target *t = target_for(surf);
    if (!t) return;
    t->typed = typed; t->focus = focus;
    if (focus && g_kb_focus == t) focus(1);
}
int rl_key_repeat(void) {
    if (!g_rep.key || !g_kb_focus || !g_kb_focus->typed || g_rep_rate <= 0) { g_rep.key = 0; return -1; }
    uint64_t now = rl_now();
    if (now >= g_rep.at) {
        g_kb_focus->typed(g_rep.sym, g_rep.mods, g_rep.ch);
        g_rep.at = now + 1000 / (uint64_t)g_rep_rate;
    }
    return (int)(g_rep.at - now);
}
static int mod_on(const char *name) { return g_xkb_state && xkb_state_mod_name_is_active(g_xkb_state, name, XKB_STATE_MODS_EFFECTIVE) > 0; }

// A press on a surface that is typed into.
static void typed_key(Target *t, uint32_t key, xkb_keysym_t sym) {
    uint32_t mods = (mod_on(XKB_MOD_NAME_CTRL) ? RL_CTRL : 0) | (mod_on(XKB_MOD_NAME_SHIFT) ? RL_SHIFT : 0) | (mod_on(XKB_MOD_NAME_ALT) ? RL_ALT : 0);
    g_rep.key = 0;
    if (!g_compose && g_xkb) {
        const char *loc = getenv("LC_ALL");
        if (!loc || !*loc) loc = getenv("LC_CTYPE");
        if (!loc || !*loc) loc = getenv("LANG");
        g_compose_table = xkb_compose_table_new_from_locale(g_xkb, loc && *loc ? loc : "C", XKB_COMPOSE_COMPILE_NO_FLAGS);
        if (!g_compose_table) g_compose_table = xkb_compose_table_new_from_locale(g_xkb, "en_US.UTF-8", XKB_COMPOSE_COMPILE_NO_FLAGS);
        if (g_compose_table) g_compose = xkb_compose_state_new(g_compose_table, XKB_COMPOSE_STATE_NO_FLAGS);
    }
    if (g_compose && !(mods & RL_CTRL) && xkb_compose_state_feed(g_compose, sym) == XKB_COMPOSE_FEED_ACCEPTED) {
        enum xkb_compose_status st = xkb_compose_state_get_status(g_compose);
        if (st == XKB_COMPOSE_COMPOSING) return;
        if (st == XKB_COMPOSE_CANCELLED) { xkb_compose_state_reset(g_compose); return; }
        if (st == XKB_COMPOSE_COMPOSED) {
            char text[64];
            int n = xkb_compose_state_get_utf8(g_compose, text, sizeof text);
            xkb_compose_state_reset(g_compose);
            const unsigned char *p = (const unsigned char *)text;
            for (int i = 0; i < n && i < (int)sizeof text - 1;) {
                int more = p[i] >= 0xF0 ? 3 : p[i] >= 0xE0 ? 2 : p[i] >= 0xC0 ? 1 : 0;
                uint32_t ch = more == 3 ? p[i] & 7u : more == 2 ? p[i] & 15u : more == 1 ? p[i] & 31u : p[i];
                for (int k = 1; k <= more && i + k < n; k++) ch = (ch << 6) | (p[i + k] & 63u);
                i += more + 1;
                t->typed(0, mods, ch);
            }
            return;
        }
    }
    uint32_t ch = 0;
    switch (sym) {
    case XKB_KEY_Escape: case XKB_KEY_Return: case XKB_KEY_KP_Enter: case XKB_KEY_BackSpace: case XKB_KEY_Delete: case XKB_KEY_KP_Delete:
    case XKB_KEY_Left: case XKB_KEY_Right: case XKB_KEY_Up: case XKB_KEY_Down:
    case XKB_KEY_KP_Left: case XKB_KEY_KP_Right: case XKB_KEY_KP_Up: case XKB_KEY_KP_Down: break;
    default:
        if (mods & RL_CTRL) ch = xkb_keysym_to_utf32(xkb_keysym_to_lower(sym));
        else {
            if ((mods & RL_ALT) || mod_on(XKB_MOD_NAME_LOGO)) return;
            ch = xkb_state_key_get_utf32(g_xkb_state, key + 8);
            sym = 0;
        }
        if (ch < 32 || ch == 127) return;
    }
    t->typed(sym, mods, ch);
    if (g_rep_rate > 0 && g_keymap && xkb_keymap_key_repeats(g_keymap, key + 8)) {
        g_rep.key = key; g_rep.sym = sym; g_rep.mods = mods; g_rep.ch = ch;
        g_rep.at = rl_now() + (uint64_t)g_rep_delay;
    }
}

static void kb_keymap(void *d, struct wl_keyboard *k, uint32_t format, int32_t fd, uint32_t size) {
    (void)d; (void)k;
    if (format == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 && size > 0) {
        char *text = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
        if (text != MAP_FAILED) {
            if (!g_xkb) g_xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
            struct xkb_keymap *km = g_xkb ? xkb_keymap_new_from_buffer(g_xkb, text, strnlen(text, size),
                                        XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS) : NULL;
            munmap(text, size);
            if (km) {
                if (g_xkb_state) xkb_state_unref(g_xkb_state);
                if (g_keymap) xkb_keymap_unref(g_keymap);
                g_keymap = km;
                g_xkb_state = xkb_state_new(km);
            }
        }
    }
    close(fd);
}
static void kb_enter(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s, struct wl_array *keys) {
    (void)d; (void)k; (void)serial; (void)keys;
    g_kb_focus = target_for(s);
    if (g_kb_focus && g_kb_focus->focus) g_kb_focus->focus(1);
    if (dbg()) fprintf(stderr, "redeye: keyboard enter%s\n", g_kb_focus ? "" : " (other surface)");
}
static void kb_leave(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s) {
    (void)d; (void)k; (void)serial; (void)s;
    Target *t = g_kb_focus;
    g_kb_focus = NULL; g_rep.key = 0;
    if (g_compose) xkb_compose_state_reset(g_compose);
    if (t && t->focus) t->focus(0);
}
static void kb_key(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t t, uint32_t key, uint32_t state) {
    (void)d; (void)k; (void)serial; (void)t;
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED) { if (key == g_rep.key) g_rep.key = 0; return; }
    // What the key means in the user's layout (so a remapped Esc works); with no keymap, the
    // physical Esc and Space keys.
    xkb_keysym_t sym = g_xkb_state ? xkb_state_key_get_one_sym(g_xkb_state, key + 8) : XKB_KEY_NoSymbol;
    if (!g_xkb_state) sym = key == EVDEV_ESC ? XKB_KEY_Escape : key == EVDEV_SPACE ? XKB_KEY_space : XKB_KEY_NoSymbol;
    int shift = g_xkb_state && xkb_state_mod_name_is_active(g_xkb_state, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE) > 0;
    if (dbg()) fprintf(stderr, "redeye: key %u sym 0x%x\n", key, (unsigned)sym);
    if (g_kb_focus && g_kb_focus->typed && g_xkb_state) { typed_key(g_kb_focus, key, sym); return; }
    if (g_kb_focus && g_kb_focus->key) g_kb_focus->key(g_kb_focus->ud, sym, shift);
}
static void kb_mods(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group) {
    (void)d; (void)k; (void)serial;
    if (g_xkb_state) xkb_state_update_mask(g_xkb_state, depressed, latched, locked, 0, 0, group);
}
static void kb_repeat(void *d, struct wl_keyboard *k, int32_t rate, int32_t delay) { (void)d; (void)k; g_rep_rate = rate; g_rep_delay = delay; }
static const struct wl_keyboard_listener kb_listener = { kb_keymap, kb_enter, kb_leave, kb_key, kb_mods, kb_repeat };

// Takes or gives up the pointer and keyboard to match what the seat has right now.
static void sync_input(void) {
    if (!rl_seat) return;
    int want_ptr = (g_caps & WL_SEAT_CAPABILITY_POINTER) != 0, want_kb = (g_caps & WL_SEAT_CAPABILITY_KEYBOARD) != 0;
    if (want_ptr && !g_pointer) {
        g_pointer = wl_seat_get_pointer(rl_seat);
        wl_pointer_add_listener(g_pointer, &ptr_listener, NULL);
    } else if (!want_ptr && g_pointer) {
        wl_pointer_release(g_pointer); g_pointer = NULL; g_ptr_focus = NULL;
    }
    if (want_kb && !g_keyboard) {
        g_keyboard = wl_seat_get_keyboard(rl_seat);
        wl_keyboard_add_listener(g_keyboard, &kb_listener, NULL);
    } else if (!want_kb && g_keyboard) {
        wl_keyboard_release(g_keyboard); g_keyboard = NULL; g_kb_focus = NULL;
    }
    if (dbg()) fprintf(stderr, "redeye: seat has%s%s\n", want_ptr ? " pointer" : "", want_kb ? " keyboard" : "");
}

// The overlay's share of the input.
static void ov_pointer(void *ud, int kind, double x, double y, uint32_t button, uint32_t serial) {
    (void)ud; (void)serial;
    if (kind == RL_ENTER || kind == RL_MOTION) {
        ov.px = x; ov.py = y;
        ov_push(ov.down ? EV_DRAG : EV_MOVE, 0, x, y);
    } else if (kind == RL_DOWN || kind == RL_UP) {
        int pressed = kind == RL_DOWN;
        if (button == BTN_RIGHT_) { if (pressed) ov_push(EV_KEY, KEY_ESCAPE, 0, 0); return; }
        if (button != BTN_LEFT_) return;
        if (pressed && !ov.down) { ov.down = 1; ov_push(EV_DOWN, 0, ov.px, ov.py); }
        else if (!pressed && ov.down) { ov.down = 0; ov_push(EV_UP, 0, ov.px, ov.py); }
    }
}
static void ov_key(void *ud, xkb_keysym_t sym, int shift) {
    (void)ud; (void)shift;
    if (sym == XKB_KEY_Escape) ov_push(EV_KEY, KEY_ESCAPE, 0, 0);
    else if (sym == XKB_KEY_space) ov_push(EV_KEY, KEY_SPACE, 0, 0);
}

// Reads and dispatches Wayland events for up to `ms` milliseconds (-1: until something arrives).
int rl_pump(int ms);
static int pump(int ms) { return rl_pump(ms); }
int rl_pump(int ms) {
    if (rl_prepare(rl_dpy) < 0) return -1;
    wl_display_flush(rl_dpy);
    struct pollfd pfd = { wl_display_get_fd(rl_dpy), POLLIN, 0 };
    int pr = poll(&pfd, 1, ms);
    if (pr > 0) wl_display_read_events(rl_dpy); else wl_display_cancel_read(rl_dpy);
    return wl_display_dispatch_pending(rl_dpy);
}
static void pump_for(int ms) {
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
        clock_gettime(CLOCK_MONOTONIC, &t1);
        long spent = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
        if (spent >= ms) break;
        if (pump((int)(ms - spent)) < 0) break;
    }
}

void redeye_overlay_close(void);
int rl_picking(void) { return ov.open; }

// One pick, or one scrolling capture, at a time, whichever Redeye it belongs to: a second overlay would
// show a picture of the first one, and take its keys. A descriptor that holds the lock until it is closed
// or the process ends; -1 when another process has it, -2 when there is no place for it (better to go on
// than to refuse).
int rl_only_one(const char *what) {
    const char *home = getenv("HOME");
    char path[1200];
    snprintf(path, sizeof path, "%s/.local/state/redeye", home ? home : "/tmp");
    redeye_ensure_dir((const uint8_t *)path, strlen(path));
    snprintf(path + strlen(path), sizeof path - strlen(path), "/%s.lock", what);
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) return -2;
    if (flock(fd, LOCK_EX | LOCK_NB) == 0) return fd;
    int taken = errno == EWOULDBLOCK;
    close(fd);
    return taken ? -1 : -2;
}
static int g_pick_lock = -1;
// On GNOME the extension keeps the app's previews above everything, the picker too: they are away for as
// long as it is open.
static int g_pick_held;
static void pick_hold(int on) {
    if (on == g_pick_held) return;
    g_pick_held = on;
    if (on) rl_previews_hide(); else rl_previews_back();
}

// Opens the overlay on display `index`, showing the given RGBA frame. 0 ok, 1 no such display,
// 2 the compositor never showed it, 3 bad frame or no memory, 4 another pick is already open.
int32_t redeye_overlay_open(const uint8_t *rgba, size_t len, uint32_t pw, uint32_t ph, uint32_t index) {
    if ((size_t)pw * ph * 4 > len || pw == 0 || ph == 0) return 3;
    if (ensure() || index >= (uint32_t)rl_nout) return 1;
    if (!rl_layer_shell && !rl_wm_base) return 2;
    memset(&ov, 0, sizeof ov);
    g_pick_lock = rl_only_one("pick");
    if (g_pick_lock == -1) return 4;
    if (!rl_layer_shell && rl_shell_here() == 1) pick_hold(1);
    ov.out = &rl_out[index];
    ov.pw = pw; ov.ph = ph;
    ov.lw = ov.out->lw; ov.lh = ov.out->lh;
    ov.cx = -1; ov.cy = -1;

    // The frame as cairo wants it: native-endian xRGB.
    ov.frame_px = malloc((size_t)pw * ph * 4);
    if (!ov.frame_px) { redeye_overlay_close(); return 3; }
    for (size_t i = 0, n = (size_t)pw * ph; i < n; i++) {
        uint32_t v = ((uint32_t)rgba[i * 4] << 16) | ((uint32_t)rgba[i * 4 + 1] << 8) | rgba[i * 4 + 2] | 0xFF000000u;
        memcpy(ov.frame_px + i * 4, &v, 4);
    }
    ov.frame = cairo_image_surface_create_for_data(ov.frame_px, CAIRO_FORMAT_RGB24, (int)pw, (int)ph, (int)pw * 4);

    ov.surf = wl_compositor_create_surface(rl_comp);
    if (rl_layer_shell) {
        ov.layer = zwlr_layer_shell_v1_get_layer_surface(rl_layer_shell, ov.surf, ov.out->out,
                                                         ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "redeye");
        zwlr_layer_surface_v1_add_listener(ov.layer, &layer_listener, NULL);
        zwlr_layer_surface_v1_set_anchor(ov.layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                                                   ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
        zwlr_layer_surface_v1_set_exclusive_zone(ov.layer, -1);
        zwlr_layer_surface_v1_set_keyboard_interactivity(ov.layer, 1);   // exclusive
    }
    if (rl_viewporter) ov.viewport = wp_viewporter_get_viewport(rl_viewporter, ov.surf);
    else if (ov.lw > 0) wl_surface_set_buffer_scale(ov.surf, (int32_t)((pw + (uint32_t)ov.lw / 2) / (uint32_t)ov.lw));

    rl_input_add(ov.surf, ov_pointer, ov_key, NULL, "crosshair");
    if (rq_active()) rq_seen = 1;
    rl_last_output = (int)index;

    if (ov.layer) wl_surface_commit(ov.surf);   // the first commit, without a buffer, asks for a configure
    else rl_plain_open(&ov.plain, ov.surf, "Redeye", ov.lw, ov.lh, ov.out->out, 0, ov_sized, ov_closed);
    ov.open = 1;
    for (int i = 0; i < 100 && !ov.configured && !ov.closed; i++) {
        if (pump(50) < 0) break;
    }
    if (!ov.configured) { redeye_overlay_close(); return 2; }
    ov_draw();
    return 0;
}

// REDEYE_SELFTEST=drag|click|esc|space replays fixed input so the overlay can be exercised unattended.
static int scripted(RedeyeEvent *ev) {
    const char *mode = getenv("REDEYE_SELFTEST");
    if (!mode) return 0;
    pump_for(150);
    int i = ov.script_step++;
    memset(ev, 0, sizeof *ev);
    if (strcmp(mode, "drag") == 0) {
        static const RedeyeEvent seq[] = {
            {EV_MOVE, 0, 90, 90}, {EV_DOWN, 0, 100, 100}, {EV_DRAG, 0, 260, 180},
            {EV_DRAG, 0, 420, 300}, {EV_UP, 0, 420, 300},
        };
        *ev = seq[i < 5 ? i : 4];
    } else if (strcmp(mode, "click") == 0) {
        static const RedeyeEvent seq[] = { {EV_MOVE, 0, 200, 200}, {EV_DOWN, 0, 200, 200}, {EV_UP, 0, 200, 200} };
        *ev = seq[i < 3 ? i : 2];
    } else if (strcmp(mode, "space") == 0) {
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
    memset(ev, 0, sizeof *ev);
    if (!ov.open) { ev->kind = EV_KEY; ev->key = KEY_ESCAPE; return; }
    if (scripted(ev)) return;
    for (;;) {
        if (ov.qhead != ov.qtail) {
            *ev = ov.queue[ov.qhead];
            ov.qhead = (ov.qhead + 1) % 256;
            // Pointer motion arrives far faster than the screen redraws: keep only the newest of a run.
            while ((ev->kind == EV_MOVE || ev->kind == EV_DRAG) && ov.qhead != ov.qtail &&
                   ov.queue[ov.qhead].kind == ev->kind) {
                *ev = ov.queue[ov.qhead];
                ov.qhead = (ov.qhead + 1) % 256;
            }
            return;
        }
        // The compositor took the surface away (output unplugged) or the connection died: cancel.
        if (g_pick_held) { rl_previews_hide(); rl_previews_back(); }   // the app forgets it after a while
        if (ov.closed || rl_pick_wait(g_pick_held ? 3000 : -1) < 0) { ev->kind = EV_KEY; ev->key = KEY_ESCAPE; return; }
    }
}

// Redraws with a selection (w of 0 for none), the pointer position (x < 0 hides the loupe) and the
// size in pixels to print beside the selection.
void redeye_overlay_show(int64_t x, int64_t y, int64_t w, int64_t h, double cx, double cy,
                         int64_t label_w, int64_t label_h) {
    if (!ov.open) return;
    ov.hx = x; ov.hy = y; ov.hw = w; ov.hh = h;
    ov.cx = cx; ov.cy = cy; ov.label_w = label_w; ov.label_h = label_h;
    ov_draw();
}

// Hyprland fades a closed surface out, for as long as the person's settings say, and until then it is in
// every picture of the screen. What fades is the last thing shown, so that has to be nothing.
static void vanished(void *d, struct wl_callback *cb, uint32_t t) { (void)t; *(int *)d = 1; wl_callback_destroy(cb); }
static const struct wl_callback_listener vanish_listener = { vanished };
void rl_vanish(struct wl_surface *surf, struct wp_viewport *view) {
    static int gone;   // outlives this call: the answer may come late
    cairo_surface_t *cs = NULL;
    struct wl_buffer *b = surf && rl_layer_shell ? rl_buffer(1, 1, &cs) : NULL;
    if (!b) return;
    cairo_surface_destroy(cs);
    if (!view) wl_surface_set_buffer_scale(surf, 1);
    wl_surface_attach(surf, b, 0, 0);
    wl_surface_damage_buffer(surf, 0, 0, 1, 1);
    gone = 0;
    wl_callback_add_listener(wl_surface_frame(surf), &vanish_listener, &gone);
    wl_surface_commit(surf);
    for (uint64_t end = rl_now() + 100, now; !gone && (now = rl_now()) < end;) if (rl_pump((int)(end - now)) < 0) break;
}

void redeye_overlay_close(void) {
    if (g_pick_lock >= 0) { close(g_pick_lock); g_pick_lock = -1; }
    pick_hold(0);
    if (!ov.open) { free(ov.frame_px); memset(&ov, 0, sizeof ov); return; }
    if (ov.layer && ov.configured && !ov.closed) { ov.configured = 0; rl_vanish(ov.surf, ov.viewport); }
    if (ov.frame_cb) wl_callback_destroy(ov.frame_cb);
    if (ov.surf) rl_input_remove(ov.surf);
    if (ov.viewport) wp_viewport_destroy(ov.viewport);
    if (ov.layer) zwlr_layer_surface_v1_destroy(ov.layer);
    rl_plain_close(&ov.plain);
    if (ov.surf) wl_surface_destroy(ov.surf);
    for (int i = 0; i < NBUF; i++) {
        OvBuf *b = &ov.bufs[i];
        if (b->cs) cairo_surface_destroy(b->cs);
        if (b->buf) wl_buffer_destroy(b->buf);
        if (b->data) munmap(b->data, b->size);
    }
    if (ov.frame) cairo_surface_destroy(ov.frame);
    free(ov.frame_px);
    memset(&ov, 0, sizeof ov);
    // Make sure the overlay is gone from the screen before the caller goes on.
    wl_display_roundtrip(rl_dpy);
}

// KDE's portal puts the pointer in its pictures. For the moment of the shot it is hidden: a clear
// surface over each display, whose cursor is none.
static struct { struct wl_surface *surf; struct zwlr_layer_surface_v1 *layer; struct wp_viewport *view; int w, h, ready; } g_veil[RL_MAX_OUTPUTS];
static int g_veiled;
static void veil_configure(void *d, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h) {
    int i = (int)(intptr_t)d;
    zwlr_layer_surface_v1_ack_configure(l, serial);
    if (!w || !h) return;
    if (!g_veil[i].ready) {
        cairo_surface_t *cs = NULL;
        struct wl_buffer *b = rl_buffer(1, 1, &cs);
        if (!b) return;
        cairo_surface_destroy(cs);
        wl_surface_attach(g_veil[i].surf, b, 0, 0);
    }
    g_veil[i].ready = 1;
    wp_viewport_set_destination(g_veil[i].view, (int)w, (int)h);
    wl_surface_commit(g_veil[i].surf);
}
static void veil_closed(void *d, struct zwlr_layer_surface_v1 *l) { (void)d; (void)l; }
static const struct zwlr_layer_surface_v1_listener veil_listener = { veil_configure, veil_closed };
static void veil_pointer(void *ud, int kind, double x, double y, uint32_t button, uint32_t serial) {
    (void)ud; (void)x; (void)y; (void)button; (void)serial;
    if (kind == RL_ENTER) g_veiled = 1;
}
void rl_pointer_hide(void) {
    if (!rl_layer_shell || !rl_viewporter || !g_pointer) return;
    g_veiled = 0;
    for (int i = 0; i < rl_nout; i++) {
        g_veil[i].ready = 0;
        g_veil[i].surf = wl_compositor_create_surface(rl_comp);
        g_veil[i].view = wp_viewporter_get_viewport(rl_viewporter, g_veil[i].surf);
        rl_input_add(g_veil[i].surf, veil_pointer, NULL, NULL, "");
        g_veil[i].layer = zwlr_layer_shell_v1_get_layer_surface(rl_layer_shell, g_veil[i].surf, rl_out[i].out, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "redeye-veil");
        zwlr_layer_surface_v1_add_listener(g_veil[i].layer, &veil_listener, (void *)(intptr_t)i);
        zwlr_layer_surface_v1_set_anchor(g_veil[i].layer, 15);
        zwlr_layer_surface_v1_set_exclusive_zone(g_veil[i].layer, -1);
        zwlr_layer_surface_v1_set_keyboard_interactivity(g_veil[i].layer, 0);
        wl_surface_commit(g_veil[i].surf);
    }
    uint64_t end = rl_now() + 200;
    while (!g_veiled && rl_now() < end) if (rl_pump(20) < 0) break;
    // One more frame, for the display to be drawn without it.
    end = rl_now() + 30;
    while (rl_now() < end) if (rl_pump(10) < 0) break;
}
void rl_pointer_show(void) {
    for (int i = 0; i < RL_MAX_OUTPUTS; i++) {
        if (!g_veil[i].surf) continue;
        rl_input_remove(g_veil[i].surf);
        wp_viewport_destroy(g_veil[i].view);
        zwlr_layer_surface_v1_destroy(g_veil[i].layer);
        wl_surface_destroy(g_veil[i].surf);
        memset(&g_veil[i], 0, sizeof g_veil[i]);
    }
    if (rl_dpy) wl_display_flush(rl_dpy);
}
