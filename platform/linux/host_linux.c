// The Linux host for Redeye: Wayland capture (wlr-screencopy), a layer-shell overlay drawn with
// cairo, the clipboard through data-control, and window rectangles from Hyprland's IPC socket.
// It reports raw facts and input; the rules live in src/*.blood, as on the other systems.
#define _GNU_SOURCE
#include <cairo.h>
#include <pango/pangocairo.h>
#include <wayland-client.h>
#include <wayland-cursor.h>
#include <xkbcommon/xkbcommon.h>

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

typedef struct { uint32_t kind, key; double x, y; } RedeyeEvent;
typedef struct { uint32_t year, month, day, hour, minute, second; } RedeyeStamp;
enum { EV_NONE = 0, EV_DOWN = 1, EV_DRAG = 2, EV_UP = 3, EV_MOVE = 4, EV_KEY = 5 };
enum { KEY_ESCAPE = 1, KEY_SPACE = 2 };
enum { EVDEV_ESC = 1, EVDEV_SPACE = 57, BTN_LEFT_ = 0x110, BTN_RIGHT_ = 0x111 };

// REDEYE_DEBUG=1 prints input and surface events to stderr.
static int dbg(void) { static int v = -1; if (v < 0) v = getenv("REDEYE_DEBUG") != NULL; return v; }

// ---------------------------------------------------------------------------------------------
// Connection and outputs

#define MAX_OUTPUTS 16
typedef struct {
    struct wl_output *out;
    struct zxdg_output_v1 *xdg;
    int32_t lx, ly, lw, lh;      // logical geometry (xdg-output)
    int32_t mode_w, mode_h, px, py, int_scale, transform;
    char name[64];
} Output;

static struct wl_display *g_dpy;
static struct wl_registry *g_reg;
static struct wl_compositor *g_comp;
static struct wl_shm *g_shm;
static struct wl_seat *g_seat;
static struct zxdg_output_manager_v1 *g_xdg_mgr;
static struct zwlr_layer_shell_v1 *g_layer_shell;
static struct zwlr_screencopy_manager_v1 *g_screencopy;
static uint32_t g_screencopy_ver;
static struct wp_viewporter *g_viewporter;
static Output g_out[MAX_OUTPUTS];
static int g_nout;

static void out_geometry(void *d, struct wl_output *o, int32_t x, int32_t y, int32_t pw, int32_t ph,
                         int32_t sub, const char *make, const char *model, int32_t transform) {
    (void)o; (void)pw; (void)ph; (void)sub; (void)make; (void)model;
    Output *u = d; u->px = x; u->py = y; u->transform = transform;
}
static void out_mode(void *d, struct wl_output *o, uint32_t flags, int32_t w, int32_t h, int32_t refresh) {
    (void)o; (void)refresh;
    Output *u = d;
    if (flags & WL_OUTPUT_MODE_CURRENT) { u->mode_w = w; u->mode_h = h; }
}
static void out_done(void *d, struct wl_output *o) { (void)d; (void)o; }
static void out_scale(void *d, struct wl_output *o, int32_t f) { (void)o; ((Output *)d)->int_scale = f; }
static void out_name(void *d, struct wl_output *o, const char *name) {
    (void)o; snprintf(((Output *)d)->name, sizeof ((Output *)d)->name, "%s", name);
}
static void out_desc(void *d, struct wl_output *o, const char *s) { (void)d; (void)o; (void)s; }
static const struct wl_output_listener out_listener = {
    out_geometry, out_mode, out_done, out_scale, out_name, out_desc,
};

static void xo_pos(void *d, struct zxdg_output_v1 *x, int32_t lx, int32_t ly) { (void)x; Output *u = d; u->lx = lx; u->ly = ly; }
static void xo_size(void *d, struct zxdg_output_v1 *x, int32_t w, int32_t h) { (void)x; Output *u = d; u->lw = w; u->lh = h; }
static void xo_done(void *d, struct zxdg_output_v1 *x) { (void)d; (void)x; }
static void xo_name(void *d, struct zxdg_output_v1 *x, const char *name) {
    (void)x; Output *u = d;
    if (!u->name[0]) snprintf(u->name, sizeof u->name, "%s", name);
}
static void xo_desc(void *d, struct zxdg_output_v1 *x, const char *s) { (void)d; (void)x; (void)s; }
static const struct zxdg_output_v1_listener xo_listener = { xo_pos, xo_size, xo_done, xo_name, xo_desc };

// Keyboards and pointers come and go (a dock, a virtual keyboard): follow the seat's capabilities.
static uint32_t g_caps;
static void ov_sync_input(void);
static void seat_caps(void *d, struct wl_seat *seat, uint32_t caps) { (void)d; (void)seat; g_caps = caps; ov_sync_input(); }
static void seat_name(void *d, struct wl_seat *seat, const char *name) { (void)d; (void)seat; (void)name; }
static const struct wl_seat_listener seat_listener = { seat_caps, seat_name };

static void reg_global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t ver) {
    (void)d;
    if (!strcmp(iface, wl_compositor_interface.name)) {
        g_comp = wl_registry_bind(r, name, &wl_compositor_interface, ver < 4 ? ver : 4);
    } else if (!strcmp(iface, wl_shm_interface.name)) {
        g_shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    } else if (!strcmp(iface, wl_seat_interface.name)) {
        if (!g_seat) {
            g_seat = wl_registry_bind(r, name, &wl_seat_interface, ver < 5 ? ver : 5);
            wl_seat_add_listener(g_seat, &seat_listener, NULL);
        }
    } else if (!strcmp(iface, wl_output_interface.name)) {
        if (g_nout < MAX_OUTPUTS) {
            Output *u = &g_out[g_nout++];
            memset(u, 0, sizeof *u);
            u->int_scale = 1;
            u->out = wl_registry_bind(r, name, &wl_output_interface, ver < 4 ? ver : 4);
            wl_output_add_listener(u->out, &out_listener, u);
        }
    } else if (!strcmp(iface, zxdg_output_manager_v1_interface.name)) {
        g_xdg_mgr = wl_registry_bind(r, name, &zxdg_output_manager_v1_interface, ver < 3 ? ver : 3);
    } else if (!strcmp(iface, zwlr_layer_shell_v1_interface.name)) {
        g_layer_shell = wl_registry_bind(r, name, &zwlr_layer_shell_v1_interface, ver < 4 ? ver : 4);
    } else if (!strcmp(iface, zwlr_screencopy_manager_v1_interface.name)) {
        g_screencopy_ver = ver < 3 ? ver : 3;
        g_screencopy = wl_registry_bind(r, name, &zwlr_screencopy_manager_v1_interface, g_screencopy_ver);
    } else if (!strcmp(iface, wp_viewporter_interface.name)) {
        g_viewporter = wl_registry_bind(r, name, &wp_viewporter_interface, 1);
    }
}
static void reg_remove(void *d, struct wl_registry *r, uint32_t name) { (void)d; (void)r; (void)name; }
static const struct wl_registry_listener reg_listener = { reg_global, reg_remove };

// Connects once. 0 when a Wayland session with at least one output is there.
static int ensure(void) {
    static int tried, ok;
    if (tried) return ok ? 0 : 1;
    tried = 1;
    g_dpy = wl_display_connect(NULL);
    if (!g_dpy) return 1;
    g_reg = wl_display_get_registry(g_dpy);
    wl_registry_add_listener(g_reg, &reg_listener, NULL);
    wl_display_roundtrip(g_dpy);
    if (g_xdg_mgr) {
        for (int i = 0; i < g_nout; i++) {
            g_out[i].xdg = zxdg_output_manager_v1_get_xdg_output(g_xdg_mgr, g_out[i].out);
            zxdg_output_v1_add_listener(g_out[i].xdg, &xo_listener, &g_out[i]);
        }
    }
    wl_display_roundtrip(g_dpy);
    for (int i = 0; i < g_nout; i++) {
        Output *u = &g_out[i];
        if (u->lw <= 0 || u->lh <= 0) {   // no xdg-output: derive from the mode and integer scale
            int s = u->int_scale > 0 ? u->int_scale : 1;
            u->lx = u->px; u->ly = u->py; u->lw = u->mode_w / s; u->lh = u->mode_h / s;
        }
    }
    ok = g_nout > 0 && g_comp && g_shm;
    return ok ? 0 : 1;
}

int32_t redeye_permission(void) { return 1; }
int32_t redeye_request_permission(void) { return 1; }
int32_t redeye_in_bundle(void) { return 0; }

int32_t redeye_display_count(void) { return ensure() ? 0 : g_nout; }

int32_t redeye_display_info(uint32_t index, int64_t *x, int64_t *y, int64_t *w, int64_t *h, double *scale) {
    if (ensure() || index >= (uint32_t)g_nout) return 1;
    Output *u = &g_out[index];
    *x = u->lx; *y = u->ly; *w = u->lw; *h = u->lh;
    // A rotated output reports its mode unrotated; compare the matching sides.
    int mw = u->mode_w, lw = u->lw;
    if ((u->transform & 1) && u->mode_h > 0) mw = u->mode_h;
    *scale = (mw > 0 && lw > 0) ? (double)mw / (double)lw : (double)u->int_scale;
    return 0;
}

// ---------------------------------------------------------------------------------------------
// Shared memory buffers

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

static void shot_start_copy(Shot *s, struct zwlr_screencopy_frame_v1 *f) {
    if (s->copied || !s->have_buffer) return;
    s->copied = 1;
    s->size = (size_t)s->stride * s->h;
    int fd = shm_file(s->size);
    if (fd < 0) { s->failed = 1; return; }
    s->data = mmap(NULL, s->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (s->data == MAP_FAILED) { s->data = NULL; close(fd); s->failed = 1; return; }
    struct wl_shm_pool *pool = wl_shm_create_pool(g_shm, fd, (int32_t)s->size);
    s->buffer = wl_shm_pool_create_buffer(pool, 0, (int32_t)s->w, (int32_t)s->h, (int32_t)s->stride, s->format);
    wl_shm_pool_destroy(pool);
    close(fd);
    zwlr_screencopy_frame_v1_copy(f, s->buffer);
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

// Captures a rectangle given in global logical points into straight RGBA.
// 0 ok, 1 unsupported here, 2 timeout, 3 failed, 4 buffer too small.
int32_t redeye_grab(uint8_t *buf, size_t len, int64_t x, int64_t y, int64_t w, int64_t h,
                    uint32_t *out_w, uint32_t *out_h) {
    if (ensure() || !g_screencopy) return 1;
    if (w <= 0 || h <= 0) return 3;
    // The output that holds the middle of the rectangle; else the first one it touches.
    Output *u = NULL;
    int64_t mx = x + w / 2, my = y + h / 2;
    for (int i = 0; i < g_nout && !u; i++) {
        Output *c = &g_out[i];
        if (mx >= c->lx && mx < c->lx + c->lw && my >= c->ly && my < c->ly + c->lh) u = c;
    }
    for (int i = 0; i < g_nout && !u; i++) {
        Output *c = &g_out[i];
        if (x < c->lx + c->lw && x + w > c->lx && y < c->ly + c->lh && y + h > c->ly) u = c;
    }
    if (!u) return 3;

    Shot s = {0};
    struct zwlr_screencopy_frame_v1 *f = zwlr_screencopy_manager_v1_capture_output(g_screencopy, 0, u->out);
    zwlr_screencopy_frame_v1_add_listener(f, &sc_listener, &s);
    wl_display_flush(g_dpy);
    struct timespec t0; clock_gettime(CLOCK_MONOTONIC, &t0);
    int rc = 0;
    while (!s.done && !s.failed) {
        struct pollfd pfd = { wl_display_get_fd(g_dpy), POLLIN, 0 };
        while (wl_display_prepare_read(g_dpy) != 0) wl_display_dispatch_pending(g_dpy);
        wl_display_flush(g_dpy);
        int pr = poll(&pfd, 1, 500);
        if (pr > 0) wl_display_read_events(g_dpy); else wl_display_cancel_read(g_dpy);
        if (wl_display_dispatch_pending(g_dpy) < 0) { s.failed = 1; break; }
        struct timespec t1; clock_gettime(CLOCK_MONOTONIC, &t1);
        if (t1.tv_sec - t0.tv_sec >= 5) { rc = 2; break; }
    }
    if (rc == 0 && (s.failed || !s.data)) rc = 3;
    if (rc == 0 && !format_known(s.format)) rc = 1;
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
            int invert = (s.flags & ZWLR_SCREENCOPY_FRAME_V1_FLAGS_Y_INVERT) != 0;
            for (int64_t row = 0; row < ph; row++) {
                int64_t sr = py + row;
                if (invert) sr = (int64_t)s.h - 1 - sr;
                const uint8_t *src = (const uint8_t *)s.data + (size_t)sr * s.stride + (size_t)px * 4;
                uint8_t *dst = buf + (size_t)row * (size_t)pw * 4;
                for (int64_t col = 0; col < pw; col++) px_rgba(s.format, src + col * 4, dst + col * 4);
            }
            *out_w = (uint32_t)pw; *out_h = (uint32_t)ph;
        }
    }
    if (s.buffer) wl_buffer_destroy(s.buffer);
    if (s.data) munmap(s.data, s.size);
    zwlr_screencopy_frame_v1_destroy(f);
    wl_display_flush(g_dpy);
    return rc;
}

// ---------------------------------------------------------------------------------------------
// Clipboard (data-control), served by a background process until something else is copied

typedef struct { const uint8_t *png; size_t len; int cancelled; struct zwlr_data_control_manager_v1 *mgr; struct wl_seat *seat; } Clip;

static void clip_send(void *d, struct zwlr_data_control_source_v1 *src, const char *mime, int32_t fd) {
    (void)src; (void)mime;
    Clip *c = d;
    size_t off = 0;
    while (off < c->len) {
        ssize_t n = write(fd, c->png + off, c->len - off);
        if (n < 0) { if (errno == EINTR) continue; break; }
        off += (size_t)n;
    }
    close(fd);
}
static void clip_cancelled(void *d, struct zwlr_data_control_source_v1 *src) { (void)src; ((Clip *)d)->cancelled = 1; }
static const struct zwlr_data_control_source_v1_listener clip_listener = { clip_send, clip_cancelled };

static void clip_global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t ver) {
    Clip *c = d;
    if (!strcmp(iface, zwlr_data_control_manager_v1_interface.name)) {
        c->mgr = wl_registry_bind(r, name, &zwlr_data_control_manager_v1_interface, ver < 2 ? ver : 2);
    } else if (!strcmp(iface, wl_seat_interface.name) && !c->seat) {
        c->seat = wl_registry_bind(r, name, &wl_seat_interface, 1);
    }
}
static const struct wl_registry_listener clip_reg_listener = { clip_global, reg_remove };

// Runs in the background process. Reports through `ready_fd`: 'k' once the selection is ours,
// 'n' if it cannot be.
static void clip_serve(const uint8_t *png, size_t len, int ready_fd) {
    Clip c = { png, len, 0, NULL, NULL };
    struct wl_display *dpy = wl_display_connect(NULL);
    if (!dpy) { (void)!write(ready_fd, "n", 1); _exit(1); }
    struct wl_registry *reg = wl_display_get_registry(dpy);
    wl_registry_add_listener(reg, &clip_reg_listener, &c);
    wl_display_roundtrip(dpy);
    if (!c.mgr || !c.seat) { (void)!write(ready_fd, "n", 1); _exit(1); }
    struct zwlr_data_control_device_v1 *dev = zwlr_data_control_manager_v1_get_data_device(c.mgr, c.seat);
    struct zwlr_data_control_source_v1 *src = zwlr_data_control_manager_v1_create_data_source(c.mgr);
    zwlr_data_control_source_v1_add_listener(src, &clip_listener, &c);
    zwlr_data_control_source_v1_offer(src, "image/png");
    zwlr_data_control_device_v1_set_selection(dev, src);
    if (wl_display_roundtrip(dpy) < 0) { (void)!write(ready_fd, "n", 1); _exit(1); }
    (void)!write(ready_fd, "k", 1);
    close(ready_fd);
    while (!c.cancelled && wl_display_dispatch(dpy) >= 0) {}
    _exit(0);
}

static int clip_wl_copy(const uint8_t *png, size_t len) {
    if (access("/usr/bin/wl-copy", X_OK) != 0 && access("/usr/local/bin/wl-copy", X_OK) != 0) return 1;
    FILE *p = popen("wl-copy --type image/png", "w");
    if (!p) return 1;
    size_t n = fwrite(png, 1, len, p);
    int st = pclose(p);
    return (n == len && st == 0) ? 0 : 1;
}

int32_t redeye_copy_png(const uint8_t *png, size_t len) {
    int pipefd[2];
    if (getenv("REDEYE_CLIPBOARD_WLCOPY") || pipe(pipefd) != 0) return clip_wl_copy(png, len);
    signal(SIGPIPE, SIG_IGN);
    pid_t pid = fork();
    if (pid < 0) { close(pipefd[0]); close(pipefd[1]); return clip_wl_copy(png, len); }
    if (pid == 0) {
        // Fork twice so the server is not our child and outlives us without becoming a zombie.
        pid_t inner = fork();
        if (inner != 0) _exit(inner < 0 ? 1 : 0);
        setsid();
        close(pipefd[0]);
        int nul = open("/dev/null", O_RDWR);
        if (nul >= 0) { dup2(nul, 0); dup2(nul, 1); dup2(nul, 2); if (nul > 2) close(nul); }
        for (int fd = 3; fd < 256; fd++) if (fd != pipefd[1]) close(fd);
        clip_serve(png, len, pipefd[1]);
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
    return clip_wl_copy(png, len);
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
    if (env && *env) snprintf(sig, sizeof sig, "%s", env);
    else {
        // No signature in the environment (ssh, a systemd unit): use the instance if there is one,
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
    if (write(fd, cmd, strlen(cmd)) < 0) { close(fd); return NULL; }
    size_t cap = 1 << 16, n = 0;
    char *buf = malloc(cap);
    if (!buf) { close(fd); return NULL; }
    for (;;) {
        if (n + 4096 > cap) {
            char *bigger = realloc(buf, cap * 2);
            if (!bigger) break;
            buf = bigger; cap *= 2;
        }
        ssize_t r = read(fd, buf + n, cap - n - 1);
        if (r <= 0) break;
        n += (size_t)r;
        if (n > (1u << 24)) break;
    }
    close(fd);
    buf[n] = 0;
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
    char *r = hypr_request("j/cursorpos");
    if (!r) return 0;
    double cx = js_num(js_get(r, "x"), -1e9), cy = js_num(js_get(r, "y"), -1e9);
    free(r);
    for (int i = 0; i < g_nout; i++) {
        Output *u = &g_out[i];
        if (cx >= u->lx && cx < u->lx + u->lw && cy >= u->ly && cy < u->ly + u->lh) return (uint32_t)i;
    }
    return 0;
}

typedef struct { int64_t x, y, w, h; int rank; int order; } Win;
static int win_cmp(const void *a, const void *b) {
    const Win *p = a, *q = b;
    if (p->rank != q->rank) return p->rank - q->rank;
    return p->order - q->order;
}

// Windows on display `index`, front to back, as x,y,w,h in points relative to that display.
// Returns how many were written (at most cap / 4). Hyprland only; elsewhere none.
int32_t redeye_windows(int64_t *out, size_t cap, uint32_t index) {
    if (ensure() || index >= (uint32_t)g_nout) return 0;
    Output *u = &g_out[index];
    char *mons = hypr_request("j/monitors");
    if (!mons) return 0;
    const char *mon = NULL;
    for (int i = 0; (mon = js_at(mons, i)); i++) {
        if (u->name[0] && js_str_eq(js_get(mon, "name"), u->name)) break;
        if (!u->name[0] && (int)js_num(js_get(mon, "x"), -1) == u->lx && (int)js_num(js_get(mon, "y"), -1) == u->ly) break;
    }
    if (!mon) { free(mons); return 0; }
    int active = (int)js_num(js_get(js_get(mon, "activeWorkspace"), "id"), 0);
    int special = (int)js_num(js_get(js_get(mon, "specialWorkspace"), "id"), 0);
    free(mons);

    char *clients = hypr_request("j/clients");
    if (!clients) return 0;
    static Win wins[256];
    int n = 0;
    const char *c;
    for (int i = 0; (c = js_at(clients, i)) && n < 256; i++) {
        if (!js_true(js_get(c, "mapped")) || js_true(js_get(c, "hidden"))) continue;
        int ws = (int)js_num(js_get(js_get(c, "workspace"), "id"), 0);
        int on_special = special != 0 && ws == special;
        if (ws != active && !on_special) continue;
        const char *at = js_get(c, "at"), *size = js_get(c, "size");
        Win w = {
            (int64_t)js_num(js_at(at, 0), 0) - u->lx, (int64_t)js_num(js_at(at, 1), 0) - u->ly,
            (int64_t)js_num(js_at(size, 0), 0), (int64_t)js_num(js_at(size, 1), 0), 0, 0,
        };
        if (w.w < 40 || w.h < 40) continue;
        if (w.x >= u->lw || w.y >= u->lh || w.x + w.w <= 0 || w.y + w.h <= 0) continue;
        // Front to back: the special workspace, then floating windows, then tiled ones; within
        // each, most recently focused first.
        w.rank = on_special ? 0 : (js_true(js_get(c, "floating")) ? 1 : 2);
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
// The overlay: a layer-shell surface over one output, showing the frozen frame

#define LOUPE 132.0
#define ZOOM 8.0
#define NBUF 3

typedef struct { struct wl_buffer *buf; void *data; size_t size; int busy; cairo_surface_t *cs; } OvBuf;

static struct {
    int open, configured, closed;
    Output *out;
    struct wl_surface *surf;
    struct zwlr_layer_surface_v1 *layer;
    struct wp_viewport *viewport;
    struct wl_pointer *pointer;
    struct wl_keyboard *keyboard;
    struct wl_surface *cursor_surf;
    struct wl_cursor_theme *cursor_theme;
    struct wl_cursor *cursor;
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
static void chip(cairo_t *cr, const char *text, double x, double y, const char *font, double size, double pad_x, double pad_y,
                 double radius, double r, double g, double b, int anchor) {
    PangoLayout *lay = pango_cairo_create_layout(cr);
    PangoFontDescription *fd = pango_font_description_from_string(font);
    pango_font_description_set_absolute_size(fd, size * PANGO_SCALE);
    pango_layout_set_font_description(lay, fd);
    pango_layout_set_text(lay, text, -1);
    int tw, th;
    pango_layout_get_pixel_size(lay, &tw, &th);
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
    if (ov.cx >= 0) {
        double cx = ov.cx, cy = ov.cy;
        double lx = cx + 24, ly = cy + 24;
        if (lx + LOUPE > ov.lw - 8) lx = cx - 24 - LOUPE;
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

    // Key hints.
    chip(cr, "Drag an area     Click a window     Space  whole screen     Esc or right click  cancel",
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
            struct wl_shm_pool *pool = wl_shm_create_pool(g_shm, fd, (int32_t)b->size);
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
    wl_display_flush(g_dpy);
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
    if (w > 0 && h > 0) { ov.lw = (int32_t)w; ov.lh = (int32_t)h; }
    if (ov.viewport) wp_viewport_set_destination(ov.viewport, ov.lw, ov.lh);
    if (dbg()) fprintf(stderr, "redeye: overlay configured %ux%u\n", w, h);
    ov.configured = 1;
}
static void layer_closed(void *d, struct zwlr_layer_surface_v1 *l) { (void)d; (void)l; ov.closed = 1; }
static const struct zwlr_layer_surface_v1_listener layer_listener = { layer_configure, layer_closed };

static void set_cursor(uint32_t serial) {
    if (!ov.pointer || !ov.cursor || !ov.cursor_surf) return;
    struct wl_cursor_image *img = ov.cursor->images[0];
    wl_pointer_set_cursor(ov.pointer, serial, ov.cursor_surf, (int32_t)img->hotspot_x, (int32_t)img->hotspot_y);
    wl_surface_attach(ov.cursor_surf, wl_cursor_image_get_buffer(img), 0, 0);
    wl_surface_damage(ov.cursor_surf, 0, 0, (int32_t)img->width, (int32_t)img->height);
    wl_surface_commit(ov.cursor_surf);
}
static void ptr_enter(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s, wl_fixed_t x, wl_fixed_t y) {
    (void)d; (void)p;
    if (s != ov.surf) return;
    set_cursor(serial);
    ov.px = wl_fixed_to_double(x); ov.py = wl_fixed_to_double(y);
    if (dbg()) fprintf(stderr, "redeye: pointer enter %.0f,%.0f\n", ov.px, ov.py);
    ov_push(ov.down ? EV_DRAG : EV_MOVE, 0, ov.px, ov.py);
}
static void ptr_leave(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s) { (void)d; (void)p; (void)serial; (void)s; }
static void ptr_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
    (void)d; (void)p; (void)t;
    ov.px = wl_fixed_to_double(x); ov.py = wl_fixed_to_double(y);
    ov_push(ov.down ? EV_DRAG : EV_MOVE, 0, ov.px, ov.py);
}
static void ptr_button(void *d, struct wl_pointer *p, uint32_t serial, uint32_t t, uint32_t button, uint32_t state) {
    (void)d; (void)p; (void)serial; (void)t;
    int pressed = state == WL_POINTER_BUTTON_STATE_PRESSED;
    if (dbg()) fprintf(stderr, "redeye: button 0x%x %s at %.0f,%.0f\n", button, pressed ? "down" : "up", ov.px, ov.py);
    if (button == BTN_RIGHT_) { if (pressed) ov_push(EV_KEY, KEY_ESCAPE, 0, 0); return; }
    if (button != BTN_LEFT_) return;
    if (pressed && !ov.down) { ov.down = 1; ov_push(EV_DOWN, 0, ov.px, ov.py); }
    else if (!pressed && ov.down) { ov.down = 0; ov_push(EV_UP, 0, ov.px, ov.py); }
}
static void ptr_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v) { (void)d; (void)p; (void)t; (void)a; (void)v; }
static void ptr_frame(void *d, struct wl_pointer *p) { (void)d; (void)p; }
static void ptr_axis_source(void *d, struct wl_pointer *p, uint32_t s) { (void)d; (void)p; (void)s; }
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
    if (dbg()) fprintf(stderr, "redeye: keyboard enter%s\n", s == ov.surf ? "" : " (other surface)");
}
static void kb_leave(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s) { (void)d; (void)k; (void)serial; (void)s; }
static void kb_key(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t t, uint32_t key, uint32_t state) {
    (void)d; (void)k; (void)serial; (void)t;
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED) return;
    // What the key means in the user's layout (so a remapped Esc works); with no keymap, the
    // physical Esc and Space keys.
    xkb_keysym_t sym = g_xkb_state ? xkb_state_key_get_one_sym(g_xkb_state, key + 8) : XKB_KEY_NoSymbol;
    if (dbg()) fprintf(stderr, "redeye: key %u sym 0x%x\n", key, (unsigned)sym);
    if (sym == XKB_KEY_Escape || (!g_xkb_state && key == EVDEV_ESC)) ov_push(EV_KEY, KEY_ESCAPE, 0, 0);
    else if (sym == XKB_KEY_space || (!g_xkb_state && key == EVDEV_SPACE)) ov_push(EV_KEY, KEY_SPACE, 0, 0);
}
static void kb_mods(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group) {
    (void)d; (void)k; (void)serial;
    if (g_xkb_state) xkb_state_update_mask(g_xkb_state, depressed, latched, locked, 0, 0, group);
}
static void kb_repeat(void *d, struct wl_keyboard *k, int32_t rate, int32_t delay) { (void)d; (void)k; (void)rate; (void)delay; }
static const struct wl_keyboard_listener kb_listener = { kb_keymap, kb_enter, kb_leave, kb_key, kb_mods, kb_repeat };

// Takes or gives up the pointer and keyboard to match what the seat has right now.
static void ov_sync_input(void) {
    if (!ov.open || !g_seat) return;
    int want_ptr = (g_caps & WL_SEAT_CAPABILITY_POINTER) != 0, want_kb = (g_caps & WL_SEAT_CAPABILITY_KEYBOARD) != 0;
    if (want_ptr && !ov.pointer) {
        ov.pointer = wl_seat_get_pointer(g_seat);
        wl_pointer_add_listener(ov.pointer, &ptr_listener, NULL);
    } else if (!want_ptr && ov.pointer) {
        wl_pointer_release(ov.pointer); ov.pointer = NULL;
    }
    if (want_kb && !ov.keyboard) {
        ov.keyboard = wl_seat_get_keyboard(g_seat);
        wl_keyboard_add_listener(ov.keyboard, &kb_listener, NULL);
    } else if (!want_kb && ov.keyboard) {
        wl_keyboard_release(ov.keyboard); ov.keyboard = NULL;
    }
    if (dbg()) fprintf(stderr, "redeye: seat has%s%s\n", want_ptr ? " pointer" : "", want_kb ? " keyboard" : "");
}

// Reads and dispatches Wayland events for up to `ms` milliseconds (-1: until something arrives).
static int pump(int ms) {
    while (wl_display_prepare_read(g_dpy) != 0) wl_display_dispatch_pending(g_dpy);
    wl_display_flush(g_dpy);
    struct pollfd pfd = { wl_display_get_fd(g_dpy), POLLIN, 0 };
    int pr = poll(&pfd, 1, ms);
    if (pr > 0) wl_display_read_events(g_dpy); else wl_display_cancel_read(g_dpy);
    return wl_display_dispatch_pending(g_dpy);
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

// Opens the overlay on display `index`, showing the given RGBA frame. 0 ok, 1 no such display,
// 2 the compositor has no layer-shell (or never showed the surface), 3 bad frame or no memory.
int32_t redeye_overlay_open(const uint8_t *rgba, size_t len, uint32_t pw, uint32_t ph, uint32_t index) {
    if ((size_t)pw * ph * 4 > len || pw == 0 || ph == 0) return 3;
    if (ensure() || index >= (uint32_t)g_nout) return 1;
    if (!g_layer_shell) return 2;
    memset(&ov, 0, sizeof ov);
    ov.out = &g_out[index];
    ov.pw = pw; ov.ph = ph;
    ov.lw = ov.out->lw; ov.lh = ov.out->lh;
    ov.cx = -1; ov.cy = -1;

    // The frame as cairo wants it: native-endian xRGB.
    ov.frame_px = malloc((size_t)pw * ph * 4);
    if (!ov.frame_px) return 3;
    for (size_t i = 0, n = (size_t)pw * ph; i < n; i++) {
        uint32_t v = ((uint32_t)rgba[i * 4] << 16) | ((uint32_t)rgba[i * 4 + 1] << 8) | rgba[i * 4 + 2] | 0xFF000000u;
        memcpy(ov.frame_px + i * 4, &v, 4);
    }
    ov.frame = cairo_image_surface_create_for_data(ov.frame_px, CAIRO_FORMAT_RGB24, (int)pw, (int)ph, (int)pw * 4);

    ov.surf = wl_compositor_create_surface(g_comp);
    ov.layer = zwlr_layer_shell_v1_get_layer_surface(g_layer_shell, ov.surf, ov.out->out,
                                                     ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "redeye");
    zwlr_layer_surface_v1_add_listener(ov.layer, &layer_listener, NULL);
    zwlr_layer_surface_v1_set_anchor(ov.layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                                               ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_exclusive_zone(ov.layer, -1);
    zwlr_layer_surface_v1_set_keyboard_interactivity(ov.layer, 1);   // exclusive
    if (g_viewporter) ov.viewport = wp_viewporter_get_viewport(g_viewporter, ov.surf);
    else if (ov.lw > 0) wl_surface_set_buffer_scale(ov.surf, (int32_t)((pw + (uint32_t)ov.lw / 2) / (uint32_t)ov.lw));

    if (g_seat) {
        const char *size_env = getenv("XCURSOR_SIZE");
        int csize = size_env ? atoi(size_env) : 24;
        ov.cursor_theme = wl_cursor_theme_load(getenv("XCURSOR_THEME"), csize > 0 ? csize : 24, g_shm);
        if (ov.cursor_theme) {
            ov.cursor = wl_cursor_theme_get_cursor(ov.cursor_theme, "crosshair");
            if (!ov.cursor) ov.cursor = wl_cursor_theme_get_cursor(ov.cursor_theme, "left_ptr");
        }
        if (ov.cursor) ov.cursor_surf = wl_compositor_create_surface(g_comp);
    }

    wl_surface_commit(ov.surf);   // the first commit, without a buffer, asks for a configure
    ov.open = 1;
    ov_sync_input();
    for (int i = 0; i < 100 && !ov.configured && !ov.closed; i++) {
        if (pump(50) < 0) break;
    }
    if (!ov.configured) { redeye_overlay_close(); return 2; }
    ov_draw();
    return 0;
}

// REDEYE_SELFTEST=drag|esc|space replays fixed input so the overlay can be exercised unattended.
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
        if (ov.closed || pump(-1) < 0) { ev->kind = EV_KEY; ev->key = KEY_ESCAPE; return; }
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

void redeye_overlay_close(void) {
    if (!ov.open) return;
    if (ov.frame_cb) wl_callback_destroy(ov.frame_cb);
    if (ov.cursor_surf) wl_surface_destroy(ov.cursor_surf);
    if (ov.cursor_theme) wl_cursor_theme_destroy(ov.cursor_theme);
    if (ov.pointer) wl_pointer_release(ov.pointer);
    if (ov.keyboard) wl_keyboard_release(ov.keyboard);
    if (ov.viewport) wp_viewport_destroy(ov.viewport);
    if (ov.layer) zwlr_layer_surface_v1_destroy(ov.layer);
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
    wl_display_roundtrip(g_dpy);
}

// ---------------------------------------------------------------------------------------------
// Not on Linux yet: the tray item, the settings window and the first-run walkthrough.
// `redeye app` exits because redeye_menu_open fails; the command line, a compositor keybind and
// the Switchblade pack are the controls for now.

int32_t redeye_menu_open(const uint8_t *version, size_t len) { (void)version; (void)len; return 1; }
void redeye_menu_state(int32_t copy, int32_t save, int32_t login, int32_t allowed, const uint8_t *folder, size_t len) {
    (void)copy; (void)save; (void)login; (void)allowed; (void)folder; (void)len;
}
uint32_t redeye_menu_event(void) { return 9; }   // quit
void redeye_menu_flash(const uint8_t *text, size_t len) { (void)text; (void)len; }
void redeye_menu_settle(void) {}
void redeye_menu_icon(int32_t show) { (void)show; }
// The corner preview is not built on Linux yet.
void redeye_thumb_show(const uint8_t *png, size_t len, int32_t saved) { (void)png; (void)len; (void)saved; }
int32_t redeye_thumb_save(const uint8_t *path, size_t len) { (void)path; (void)len; return 1; }
void redeye_thumb_close(void) {}
void redeye_settings_flag(uint32_t which, int32_t on) { (void)which; (void)on; }
void redeye_post_action(uint32_t action, int32_t only_if_idle) { (void)action; (void)only_if_idle; }
int64_t redeye_choose_folder(uint8_t *out, size_t cap) { (void)out; (void)cap; return 0; }
int32_t redeye_settings_open(void) { return 1; }
void redeye_settings_close(void) {}
// Global shortcuts belong to the compositor on Wayland: bind a key to `redeye area` there.
int32_t redeye_shortcut_set(const uint8_t *spec, size_t len) { (void)spec; (void)len; return 0; }
int64_t redeye_shortcut_take(uint8_t *out, size_t cap) { (void)out; (void)cap; return 0; }

void redeye_open_folder(const uint8_t *path, size_t len) {
    if (len == 0 || len >= 4096) return;
    char p[4096];
    memcpy(p, path, len); p[len] = 0;
    pid_t pid = fork();
    if (pid == 0) {
        if (fork() == 0) {
            setsid();
            int nul = open("/dev/null", O_RDWR);
            if (nul >= 0) { dup2(nul, 0); dup2(nul, 1); dup2(nul, 2); }
            execlp("xdg-open", "xdg-open", p, (char *)NULL);
            _exit(127);
        }
        _exit(0);
    }
    if (pid > 0) waitpid(pid, NULL, 0);
}

int32_t redeye_login_enabled(void) { return 0; }
int32_t redeye_login_set(int32_t on) { (void)on; return 1; }
int32_t redeye_onboard_open(void) { return 1; }
void redeye_onboard_show(uint32_t index, const uint8_t *title, size_t title_len, const uint8_t *body, size_t body_len,
                         const uint8_t *primary, size_t primary_len, const uint8_t *secondary, size_t secondary_len,
                         const uint8_t *check, size_t check_len, int32_t check_on) {
    (void)index; (void)title; (void)title_len; (void)body; (void)body_len; (void)primary; (void)primary_len;
    (void)secondary; (void)secondary_len; (void)check; (void)check_len; (void)check_on;
}
void redeye_onboard_close(void) {}
int32_t redeye_onboard_snapshot(const uint8_t *path, size_t len) { (void)path; (void)len; return 1; }
void redeye_open_privacy_settings(void) {}
void redeye_relaunch(void) {}

// The agent request card is not drawn on this system yet; the request is still logged.
void redeye_overlay_request(const uint8_t *a, size_t an, const uint8_t *w, size_t wn,
                            const uint8_t *r, size_t rn, const uint8_t *s, size_t sn) {
    (void)a; (void)an; (void)w; (void)wn; (void)r; (void)rn; (void)s; (void)sn;
}
int64_t redeye_caller(uint8_t *out, size_t cap) { (void)out; (void)cap; return 0; }
int32_t redeye_request_snapshot(const uint8_t *path, size_t n) { (void)path; (void)n; return 1; }

// No confirm step on this system yet: the pick itself is the consent.
int32_t redeye_thumb_confirm(const uint8_t *png, size_t len) { (void)png; (void)len; return 1; }
