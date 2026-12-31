// The Linux tray app: the event loop (Wayland and D-Bus together), one running instance, the tray
// item (StatusNotifierItem + dbusmenu), notifications, Settings, the first-run walkthrough and the
// corner preview. Everything is drawn with cairo and pango in the Redeye look. As on the other
// systems, this file shows what the core gives it and reports which control was used; what each
// action does is decided in src/app.blood.
#define _GNU_SOURCE
#include <cairo.h>
#include <pango/pangocairo.h>
#include <systemd/sd-bus.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <malloc.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "protocols/wlr-layer-shell-unstable-v1.h"
#include "protocols/viewporter.h"
#include "protocols/xdg-decoration-unstable-v1.h"
#include "protocols/xdg-shell.h"
#include "redeye_linux.h"

enum {
    ACT_AREA = 1, ACT_SCREEN = 2, ACT_COPY = 3, ACT_SAVE = 4, ACT_CHOOSE = 5, ACT_OPEN = 6, ACT_LOGIN = 7,
    ACT_QUIT = 9, ACT_GUIDE = 10, ACT_SETTINGS = 11, ACT_REOPEN = 13, ACT_LAUNCHED = 14, ACT_ICON = 15,
    ACT_THUMB_SAVE = 16, ACT_LOUPE = 17, ACT_AGENTS_FREE = 18,
    ACT_UPDATE_TICK = 19, ACT_CLEAR = 28, ACT_UPDATE_NOW = 20, ACT_AUTO_UPDATE = 21,
    ACT_HISTORY_KEEP = 22, ACT_HISTORY = 23, ACT_SCROLL = 24, ACT_MARKUP = 25, ACT_SHOW = 26,
    ONB_BASE = 100, ONB_PRIMARY = 1, ONB_SECONDARY = 2, ONB_CLOSE = 3, ONB_CHECK = 5,
    // Handled here, never sent to the core.
    LOCAL_KEYS = 0x0FFF, LOCAL_COPY_BIND = 0x1000, LOCAL_THUMB_REVEAL, LOCAL_THUMB_CLOSE,
    LOCAL_CONFIRM_SHARE, LOCAL_CONFIRM_CANCEL, LOCAL_EXTENSION,
};

#define BUS_NAME "org.arenzana.Redeye"
#define BUS_PATH "/org/arenzana/Redeye"
#define C_BG 0x17191C
#define C_WELL 0x101114
#define C_LINE 0x2A2D33
#define C_EDGE 0x3A3E46
#define C_RED 0xFF5A5F
#define C_FILL 0xC7353A
#define C_FILL_DOWN 0xA92B30
#define C_TEXT 0xFFFFFF
#define C_SOFT 0xD5D7DC
#define C_DIM 0xA9ADB6
#define SANS "Inter, sans-serif"
#define MONO "JetBrains Mono, JetBrainsMono Nerd Font, monospace"

static char g_version[32] = "";
// The text in the current language (platform/common/strings.c); English is the key.
#define T(english) redeye_tr(english)
// Chinese is drawn with the Simplified Chinese shapes of whatever CJK font the system has.
static void lay_language(PangoLayout *lay) {
    if (!strcmp(redeye_lang(), "zh")) pango_context_set_language(pango_layout_get_context(lay), pango_language_from_string("zh-cn"));
}
static int g_hidden(void) { return getenv("REDEYE_ONBOARD_HIDDEN") != NULL; }

// ---------------------------------------------------------------------------------------------
// Actions waiting for the core

// thumb: the preview it is about, 0 for none. asked: the command that waits to hear how it ended, or NULL.
static struct { uint32_t action, thumb; sd_bus_message *asked; } g_queue[64];
static int g_qhead, g_qtail;
int64_t redeye_update_platform(uint8_t *out, size_t cap);
static uint64_t g_clear_at;    // when to say that the corner has stayed clear; 0 for not at all
static uint64_t g_update_at;   // when to ask the core for the next update check; 0 before the app runs

static void post(uint32_t action, uint32_t thumb) {
    int next = (g_qtail + 1) % 64;
    if (next == g_qhead) return;
    g_queue[g_qtail].action = action; g_queue[g_qtail].thumb = thumb; g_queue[g_qtail].asked = NULL;
    g_qtail = next;
}
void redeye_post_action(uint32_t action, int32_t only_if_idle) {
    if (!only_if_idle || g_qhead == g_qtail) post(action, 0);
}
static void local_action(uint32_t action);
static void act(uint32_t action) {
    if (action >= LOCAL_KEYS) local_action(action); else redeye_post_action(action, 0);
}

// ---------------------------------------------------------------------------------------------
// Small helpers

static void spawn(const char *file, const char *a1, const char *a2, const char *a3) {
    pid_t pid = fork();
    if (pid == 0) {
        if (fork() == 0) {
            setsid();
            int nul = open("/dev/null", O_RDWR);
            if (nul >= 0) { dup2(nul, 0); dup2(nul, 1); dup2(nul, 2); }
            for (int fd = 3; fd < 256; fd++) close(fd);
            execlp(file, file, a1, a2, a3, (char *)NULL);
            _exit(127);
        }
        _exit(0);
    }
    if (pid > 0) waitpid(pid, NULL, 0);
}
static int on_path(const char *name) {
    const char *path = getenv("PATH");
    if (!path) path = "/usr/local/bin:/usr/bin:/bin";
    char buf[1024];
    while (*path) {
        size_t n = strcspn(path, ":");
        if (n > 0 && n + strlen(name) + 2 < sizeof buf) {
            snprintf(buf, sizeof buf, "%.*s/%s", (int)n, path, name);
            if (access(buf, X_OK) == 0) return 1;
        }
        path += n;
        if (*path == ':') path++;
    }
    return 0;
}
static const char *home(void) { const char *h = getenv("HOME"); return h ? h : ""; }
static const char *exe_path(void) {
    static char p[1024];
    if (!p[0]) {
        ssize_t n = readlink("/proc/self/exe", p, sizeof p - 1);
        if (n <= 0) snprintf(p, sizeof p, "redeye"); else p[n] = 0;
    }
    return p;
}
static void make_dirs(const char *path) {
    char p[1024];
    snprintf(p, sizeof p, "%s", path);
    for (char *c = p + 1; *c; c++) if (*c == '/') { *c = 0; mkdir(p, 0755); *c = '/'; }
    mkdir(p, 0755);
}

void redeye_open_folder(const uint8_t *path, size_t len) {
    if (len == 0 || len >= 4096) return;
    char p[4096];
    memcpy(p, path, len); p[len] = 0;
    spawn("xdg-open", p, NULL, NULL);
}

// The line that binds a key to Redeye in this compositor's config, and the file it goes in.
// Global shortcuts belong to the compositor on Wayland, so Redeye shows the line instead of
// registering a key itself.
static void bind_line(char *line, size_t n, char *where, size_t wn) {
    char omarchy[1024], lua[1024], binds[1024];
    snprintf(omarchy, sizeof omarchy, "%s/.local/share/omarchy", home());
    snprintf(binds, sizeof binds, "%s/.config/hypr/bindings.lua", home());
    snprintf(lua, sizeof lua, "%s/.config/hypr/hyprland.lua", home());
    const char *desk = getenv("XDG_CURRENT_DESKTOP");
    int sway = getenv("SWAYSOCK") != NULL || (desk && strcasestr(desk, "sway"));
    int hypr = !sway && (getenv("HYPRLAND_INSTANCE_SIGNATURE") || (desk && strcasestr(desk, "hyprland")));
    if (!sway && access(binds, F_OK) == 0 && (access(omarchy, F_OK) == 0 || on_path("omarchy"))) {
        snprintf(line, n, "o.bind(\"SUPER + SHIFT + S\", \"Redeye capture\", \"%s area\")", exe_path());
        snprintf(where, wn, "~/.config/hypr/bindings.lua");
    } else if (hypr && access(lua, F_OK) != 0) {
        snprintf(line, n, "bind = SUPER SHIFT, S, exec, %s area", exe_path());
        snprintf(where, wn, "~/.config/hypr/hyprland.conf");
    } else if (hypr) {
        snprintf(line, n, "hl.bind(\"SUPER + SHIFT + S\", hl.dsp.exec_cmd(\"%s area\"))", exe_path());
        snprintf(where, wn, "~/.config/hypr/hyprland.lua");
    } else if (sway) {
        snprintf(line, n, "bindsym $mod+Shift+s exec %s area", exe_path());
        snprintf(where, wn, "~/.config/sway/config");
    } else {
        snprintf(line, n, "%s area", exe_path());
        snprintf(where, wn, "%s", T("your compositor's config, as the command for a key"));
    }
}

// ---------------------------------------------------------------------------------------------
// D-Bus: one connection for the app (its name, notifications, the folder picker) and a second
// one that exists only while the tray item is shown, so hiding the item is closing it.

static sd_bus *g_bus, *g_tray;
static volatile sig_atomic_t g_signal;
static void on_signal(int sig) { (void)sig; g_signal = 1; }

static void bus_drain(sd_bus **b) {
    if (!*b) return;
    for (;;) {
        int r = sd_bus_process(*b, NULL);
        if (r < 0) { sd_bus_close(*b); sd_bus_unref(*b); *b = NULL; return; }   // the bus went away
        if (r == 0) return;
    }
}

// Waits up to `ms` (-1: until something happens) for Wayland or D-Bus traffic and handles it.
// Returns -1 when the Wayland connection is gone.
typedef struct { int fd; pid_t pid; sd_bus_message *asked; } Scroll;
static Scroll g_scrolls[4];
static void scroll_over(Scroll *s);
static int holds_sweep(void);
static int ui_wait(int ms) {
    if (!rl_dpy) {   // no display (drawing to files only): just serve the bus
        bus_drain(&g_bus); bus_drain(&g_tray); bus_drain(rl_keys_bus());
        return 0;
    }
    if (rl_prepare(rl_dpy) < 0) return -1;
    if (wl_display_flush(rl_dpy) < 0 && errno != EAGAIN) { wl_display_cancel_read(rl_dpy); return -1; }
    struct pollfd f[8];
    int n = 0;
    f[n++] = (struct pollfd){ wl_display_get_fd(rl_dpy), POLLIN, 0 };
    sd_bus *buses[3] = { g_bus, g_tray, *rl_keys_bus() };
    int timeout = ms, hold = holds_sweep();
    if (hold >= 0 && (timeout < 0 || hold < timeout)) timeout = hold;
    for (int i = 0; i < 3; i++) {
        if (!buses[i]) continue;
        int ev = sd_bus_get_events(buses[i]);
        f[n++] = (struct pollfd){ sd_bus_get_fd(buses[i]), ev < 0 ? POLLIN : (short)ev, 0 };
        uint64_t until = UINT64_MAX;
        if (sd_bus_get_timeout(buses[i], &until) >= 0 && until != UINT64_MAX) {
            struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
            uint64_t now = (uint64_t)ts.tv_sec * 1000000 + (uint64_t)ts.tv_nsec / 1000;
            int left = until <= now ? 0 : (int)((until - now) / 1000) + 1;
            if (timeout < 0 || left < timeout) timeout = left;
        }
    }
    int first = n;
    for (int i = 0; i < 4; i++) f[n++] = (struct pollfd){ g_scrolls[i].fd, POLLIN, 0 };   // -1 is skipped
    int pr = poll(f, (nfds_t)n, timeout);
    if (pr > 0 && (f[0].revents & POLLIN)) wl_display_read_events(rl_dpy); else wl_display_cancel_read(rl_dpy);
    if (pr > 0 && (f[0].revents & (POLLHUP | POLLERR))) return -1;
    if (wl_display_dispatch_pending(rl_dpy) < 0) return -1;
    for (int i = 0; pr > 0 && i < 4; i++) {
        if (g_scrolls[i].fd >= 0 && f[first + i].revents) scroll_over(&g_scrolls[i]);
    }
    bus_drain(&g_bus); bus_drain(&g_tray);
    return 0;
}
static uint64_t now_ms(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}
static void ui_wait_for(int ms) {
    uint64_t end = now_ms() + (uint64_t)ms;
    for (;;) {
        uint64_t t = now_ms();
        if (t >= end) break;
        if (ui_wait((int)(end - t)) < 0) break;
    }
}

// ---------------------------------------------------------------------------------------------
// Drawing

static void rgb(cairo_t *cr, uint32_t hex) {
    cairo_set_source_rgb(cr, ((hex >> 16) & 0xFF) / 255.0, ((hex >> 8) & 0xFF) / 255.0, (hex & 0xFF) / 255.0);
}
static void rounded(cairo_t *cr, double x, double y, double w, double h, double r) {
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 1.5 * M_PI);
    cairo_close_path(cr);
}
// Draws text at x,y. `wrap` > 0 wraps at that width; `ellipsize` 1 cuts one line with "…"
// instead, 2 allows two lines.
// Returns the height drawn; `out_w` gets the width.
static double text(cairo_t *cr, const char *s, double x, double y, const char *family, double size, PangoWeight weight,
                   uint32_t color, double wrap, int ellipsize, double spacing, double *out_w) {
    PangoLayout *lay = pango_cairo_create_layout(cr);
    lay_language(lay);
    PangoFontDescription *fd = pango_font_description_new();
    pango_font_description_set_family(fd, family);
    pango_font_description_set_absolute_size(fd, size * PANGO_SCALE);
    pango_font_description_set_weight(fd, weight);
    pango_layout_set_font_description(lay, fd);
    if (wrap > 0) {
        pango_layout_set_width(lay, (int)(wrap * PANGO_SCALE));
        if (ellipsize == 1) pango_layout_set_ellipsize(lay, PANGO_ELLIPSIZE_MIDDLE);
        else {
            pango_layout_set_wrap(lay, PANGO_WRAP_WORD_CHAR);
            if (ellipsize == 2) { pango_layout_set_height(lay, -2); pango_layout_set_ellipsize(lay, PANGO_ELLIPSIZE_END); }
        }
    }
    if (spacing > 0) pango_layout_set_spacing(lay, (int)(spacing * PANGO_SCALE));
    pango_layout_set_text(lay, s, -1);
    int tw, th;
    pango_layout_get_pixel_size(lay, &tw, &th);
    if (cr && color != 0xFF000000u) {
        rgb(cr, color);
        cairo_move_to(cr, x, y);
        pango_cairo_show_layout(cr, lay);
    }
    pango_font_description_free(fd);
    g_object_unref(lay);
    if (out_w) *out_w = tw;
    return th;
}
// Measures without drawing: the height of text laid out as text() would, and its width.
static double text_size(const char *s, const char *family, double size, PangoWeight weight, double wrap, int ellipsize,
                        double spacing, double *out_w) {
    cairo_surface_t *cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    cairo_t *cr = cairo_create(cs);
    double h = text(cr, s, 0, 0, family, size, weight, 0xFF000000u, wrap, ellipsize, spacing, out_w);
    cairo_destroy(cr); cairo_surface_destroy(cs);
    return h;
}
static double text_width(const char *s, const char *family, double size, PangoWeight weight) {
    double w = 0;
    text_size(s, family, size, weight, 0, 0, 0, &w);
    return w;
}
// The mark: two capture corners and a red dot, in a square of side `size` at x,y.
static void draw_mark(cairo_t *cr, double x, double y, double size, uint32_t corners) {
    double k = size / 96.0;
    cairo_save(cr);
    cairo_translate(cr, x, y);
    rgb(cr, corners);
    cairo_set_line_width(cr, 7 * k);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_move_to(cr, 12 * k, 40 * k); cairo_line_to(cr, 12 * k, 12 * k); cairo_line_to(cr, 40 * k, 12 * k);
    cairo_move_to(cr, 84 * k, 56 * k); cairo_line_to(cr, 84 * k, 84 * k); cairo_line_to(cr, 56 * k, 84 * k);
    cairo_stroke(cr);
    rgb(cr, C_RED);
    cairo_arc(cr, 48 * k, 48 * k, 17 * k, 0, 2 * M_PI);
    cairo_fill(cr);
    cairo_restore(cr);
}

// ---------------------------------------------------------------------------------------------
// Controls: buttons and checkboxes with hover, press and keyboard focus

enum { CTL_BUTTON = 1, CTL_CHECK = 2 };
typedef struct { int kind; double x, y, w, h; char label[96]; uint32_t action; int on, main, hidden; } Ctl;

#define BTN_H 32.0
static double button_width(const char *label) { return ceil(text_width(label, SANS, 13.5, PANGO_WEIGHT_MEDIUM)) + 32; }

static void draw_ctl(cairo_t *cr, const Ctl *c, int hover, int down, int focus) {
    if (c->hidden) return;
    if (c->kind == CTL_BUTTON) {
        rounded(cr, c->x + 0.5, c->y + 0.5, c->w - 1, c->h - 1, 8);
        if (c->main) { rgb(cr, down ? C_FILL_DOWN : C_FILL); cairo_fill(cr); }
        else {
            rgb(cr, (down || hover) ? C_LINE : 0x1E2024); cairo_fill_preserve(cr);
            rgb(cr, C_EDGE); cairo_set_line_width(cr, 1); cairo_stroke(cr);
        }
        double tw = 0;
        double th = text(cr, c->label, 0, 0, SANS, 13.5, PANGO_WEIGHT_MEDIUM, 0xFF000000u, 0, 0, 0, &tw);
        text(cr, c->label, c->x + (c->w - tw) / 2, c->y + (c->h - th) / 2 - 0.5, SANS, 13.5, PANGO_WEIGHT_MEDIUM, C_TEXT, 0, 0, 0, NULL);
        if (focus) {
            rounded(cr, c->x + 2.5, c->y + 2.5, c->w - 5, c->h - 5, 6);
            rgb(cr, C_TEXT); cairo_set_line_width(cr, 1); cairo_stroke(cr);
        }
    } else {
        double bx = c->x, by = c->y + (c->h - 16) / 2;
        rounded(cr, bx + 0.5, by + 0.5, 15, 15, 4);
        if (c->on) { rgb(cr, down ? C_FILL_DOWN : C_FILL); cairo_fill(cr); }
        else {
            rgb(cr, hover ? C_EDGE : C_LINE); cairo_fill_preserve(cr);
            rgb(cr, C_EDGE); cairo_set_line_width(cr, 1); cairo_stroke(cr);
        }
        if (c->on) {
            rgb(cr, C_TEXT);
            cairo_set_line_width(cr, 1.8);
            cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND); cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
            cairo_move_to(cr, bx + 4, by + 8.4); cairo_line_to(cr, bx + 7, by + 11.2); cairo_line_to(cr, bx + 12, by + 5);
            cairo_stroke(cr);
        }
        double th = text(cr, c->label, 0, 0, SANS, 14, PANGO_WEIGHT_NORMAL, 0xFF000000u, 0, 0, 0, NULL);
        text(cr, c->label, c->x + 24, c->y + (c->h - th) / 2, SANS, 14, PANGO_WEIGHT_NORMAL, C_TEXT, 0, 0, 0, NULL);
        if (focus) {
            rounded(cr, bx - 2.5, by - 2.5, 21, 21, 6);
            rgb(cr, C_TEXT); cairo_set_line_width(cr, 1); cairo_stroke(cr);
        }
    }
}
static int ctl_at(const Ctl *c, int n, double x, double y) {
    for (int i = 0; i < n; i++) {
        if (c[i].hidden) continue;
        if (x >= c[i].x && x < c[i].x + c[i].w && y >= c[i].y && y < c[i].y + c[i].h) return i;
    }
    return -1;
}

// ---------------------------------------------------------------------------------------------
// Buffers: one per frame, freed when the compositor releases it

typedef struct { struct wl_buffer *b; void *data; size_t size; } Buf;
static void buf_released(void *d, struct wl_buffer *b) {
    Buf *u = d;
    wl_buffer_destroy(b);
    munmap(u->data, u->size);
    free(u);
}
static const struct wl_buffer_listener buf_listener = { buf_released };

static Buf *buf_new(int pw, int ph, cairo_surface_t **cs) {
    Buf *u = calloc(1, sizeof *u);
    if (!u) return NULL;
    u->size = (size_t)pw * (size_t)ph * 4;
    int fd = rl_shm_file(u->size);
    if (fd < 0) { free(u); return NULL; }
    u->data = mmap(NULL, u->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (u->data == MAP_FAILED) { close(fd); free(u); return NULL; }
    struct wl_shm_pool *pool = wl_shm_create_pool(rl_shm, fd, (int32_t)u->size);
    u->b = wl_shm_pool_create_buffer(pool, 0, pw, ph, pw * 4, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    wl_buffer_add_listener(u->b, &buf_listener, u);
    *cs = cairo_image_surface_create_for_data(u->data, CAIRO_FORMAT_ARGB32, pw, ph, pw * 4);
    return u;
}
// The scale to draw at: the densest display's, rounded up, so text is sharp everywhere.
static int draw_scale(int output) {
    int best = 1;
    for (int i = 0; i < rl_nout; i++) {
        if (output >= 0 && i != output) continue;
        int s = rl_out[i].int_scale;
        if (rl_out[i].lw > 0 && rl_out[i].mode_w > 0) {
            int mw = (rl_out[i].transform & 1) ? rl_out[i].mode_h : rl_out[i].mode_w;
            int f = (int)ceil((double)mw / (double)rl_out[i].lw - 0.01);
            if (f > s) s = f;
        }
        if (s > best) best = s;
    }
    return best < 1 ? 1 : best > 4 ? 4 : best;
}

// ---------------------------------------------------------------------------------------------
// A window: an xdg-toplevel of a fixed size (which tiling compositors float), a painter and a
// list of controls

typedef struct Win Win;
struct Win {
    int open, configured, dirty;
    struct wl_surface *surf;
    struct xdg_surface *xs;
    struct xdg_toplevel *top;
    struct zxdg_toplevel_decoration_v1 *deco;
    struct wl_callback *frame_cb;
    int w, h;            // the designed size, in points
    int cw, ch;          // the size the compositor gave us (the content is centered in it)
    Ctl ctl[16];
    int nctl, focus, hover, down, keys;   // keys: the keyboard is in use, so show the focus
    int head, close_hover;                // our own title bar, where the desktop draws none (GNOME)
    void (*paint)(Win *, cairo_t *);
    void (*closed)(Win *);
    void (*used)(Win *, int index);
    const char *title;
};

// REDEYE_DEBUG: where each control sits, by its action code (the layout follows the language).
static void win_debug(Win *w) {
    if (!rl_debug()) return;
    for (int i = 0; i < w->nctl; i++)
        if (!w->ctl[i].hidden)
            fprintf(stderr, "redeye: ctl %u %.0f %.0f %.0f %.0f in %dx%d\n", w->ctl[i].action, w->ctl[i].x, w->ctl[i].y,
                    w->ctl[i].w, w->ctl[i].h, w->w, w->h);
}
#define WIN_HEAD 38
static void win_render(Win *w, cairo_t *cr) {
    rgb(cr, C_BG);
    cairo_paint(cr);
    if (w->head) {
        double tw = text_width(w->title, SANS, 13, PANGO_WEIGHT_MEDIUM), x = w->cw - WIN_HEAD / 2.0, y = WIN_HEAD / 2.0;
        text(cr, w->title, (w->cw - tw) / 2, 10, SANS, 13, PANGO_WEIGHT_MEDIUM, C_DIM, 0, 0, 0, NULL);
        if (w->close_hover) { rounded(cr, x - 12, y - 12, 24, 24, 6); rgb(cr, C_LINE); cairo_fill(cr); }
        rgb(cr, C_SOFT); cairo_set_line_width(cr, 1.5);
        cairo_move_to(cr, x - 4, y - 4); cairo_line_to(cr, x + 4, y + 4);
        cairo_move_to(cr, x + 4, y - 4); cairo_line_to(cr, x - 4, y + 4);
        cairo_stroke(cr);
    }
    cairo_translate(cr, (w->cw - w->w) / 2, w->head + (w->ch - w->head - w->h) / 2);
    w->paint(w, cr);
    for (int i = 0; i < w->nctl; i++) draw_ctl(cr, &w->ctl[i], w->hover == i, w->down == i, w->keys && w->focus == i);
}
static void win_frame_done(void *d, struct wl_callback *cb, uint32_t t);
static const struct wl_callback_listener win_frame_listener = { win_frame_done };
static void win_draw(Win *w) {
    if (!w->open || !w->configured) return;
    if (w->frame_cb) { w->dirty = 1; return; }
    int scale = draw_scale(-1);
    cairo_surface_t *cs = NULL;
    Buf *b = buf_new(w->cw * scale, w->ch * scale, &cs);
    if (!b) return;
    cairo_t *cr = cairo_create(cs);
    cairo_scale(cr, scale, scale);
    win_render(w, cr);
    cairo_destroy(cr);
    cairo_surface_flush(cs);
    cairo_surface_destroy(cs);
    w->dirty = 0;
    wl_surface_set_buffer_scale(w->surf, scale);
    wl_surface_attach(w->surf, b->b, 0, 0);
    wl_surface_damage_buffer(w->surf, 0, 0, w->cw * scale, w->ch * scale);
    w->frame_cb = wl_surface_frame(w->surf);
    wl_callback_add_listener(w->frame_cb, &win_frame_listener, w);
    wl_surface_commit(w->surf);
    wl_display_flush(rl_dpy);
}
static void win_frame_done(void *d, struct wl_callback *cb, uint32_t t) {
    (void)t;
    Win *w = d;
    wl_callback_destroy(cb);
    w->frame_cb = NULL;
    if (w->dirty) win_draw(w);
}
// Writes the window as a PNG without a compositor (for the docs and for checking the layout).
static int win_snapshot(Win *w, const char *path) {
    cairo_surface_t *cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w->w * 2, w->h * 2);
    cairo_t *cr = cairo_create(cs);
    cairo_scale(cr, 2, 2);
    int cw = w->cw, ch = w->ch, head = w->head;
    w->cw = w->w; w->ch = w->h; w->head = 0;
    win_render(w, cr);
    w->cw = cw; w->ch = ch; w->head = head;
    cairo_destroy(cr);
    cairo_status_t st = cairo_surface_write_to_png(cs, path);
    cairo_surface_destroy(cs);
    return st == CAIRO_STATUS_SUCCESS ? 0 : 1;
}

static void xs_configure(void *d, struct xdg_surface *xs, uint32_t serial) {
    Win *w = d;
    xdg_surface_ack_configure(xs, serial);
    w->configured = 1;
    w->dirty = 1;
    if (w->frame_cb) return;
    win_draw(w);
}
static const struct xdg_surface_listener xs_listener = { xs_configure };
static void top_configure(void *d, struct xdg_toplevel *t, int32_t cw, int32_t ch, struct wl_array *states) {
    (void)t; (void)states;
    Win *w = d;
    w->cw = cw > 0 ? cw : w->w;
    w->ch = ch > 0 ? ch : w->h + w->head;
}
static void top_close(void *d, struct xdg_toplevel *t) { (void)t; Win *w = d; if (w->closed) w->closed(w); }
static void top_bounds(void *d, struct xdg_toplevel *t, int32_t w, int32_t h) { (void)d; (void)t; (void)w; (void)h; }
static void top_caps(void *d, struct xdg_toplevel *t, struct wl_array *caps) { (void)d; (void)t; (void)caps; }
static const struct xdg_toplevel_listener top_listener = { top_configure, top_close, top_bounds, top_caps };

static void win_use(Win *w, int i) {
    if (i < 0 || i >= w->nctl || w->ctl[i].hidden) return;
    if (w->used) w->used(w, i); else act(w->ctl[i].action);
}
static void win_pointer(void *ud, int kind, double x, double y, uint32_t button, uint32_t serial) {
    Win *w = ud;
    if (w->head) {
        int over = kind != RL_LEAVE && y < w->head && x >= w->cw - w->head;
        if (over != w->close_hover) { w->close_hover = over; win_draw(w); }
        if (kind == RL_DOWN && button == 0x110 && y < w->head) {
            if (!over) xdg_toplevel_move(w->top, rl_seat, serial);
            else if (w->closed) w->closed(w);
            return;
        }
    }
    x -= (w->cw - w->w) / 2; y -= w->head + (w->ch - w->head - w->h) / 2;
    int at = ctl_at(w->ctl, w->nctl, x, y);
    int before_hover = w->hover, before_down = w->down;
    if (kind == RL_LEAVE) { w->hover = -1; w->down = -1; }
    else if (kind == RL_ENTER || kind == RL_MOTION) w->hover = at;
    else if (kind == RL_DOWN && button == 0x110) { w->down = at; w->keys = 0; if (at >= 0) w->focus = at; }
    else if (kind == RL_UP && button == 0x110) {
        int was = w->down;
        w->down = -1;
        if (was >= 0 && was == at) win_use(w, at);
    }
    if (w->open && (w->hover != before_hover || w->down != before_down || kind == RL_UP)) win_draw(w);
}
static void win_key(void *ud, xkb_keysym_t sym, int shift) {
    Win *w = ud;
    if (sym == XKB_KEY_Escape) { if (w->closed) w->closed(w); return; }
    if (sym == XKB_KEY_Tab || sym == XKB_KEY_ISO_Left_Tab) {
        int step = (sym == XKB_KEY_ISO_Left_Tab || shift) ? -1 : 1;
        int i = w->focus;
        w->keys = 1;
        for (int tries = 0; tries < w->nctl; tries++) {
            i = (i + step + w->nctl) % w->nctl;
            if (i < 0) i = w->nctl - 1;
            if (!w->ctl[i].hidden) { w->focus = i; break; }
        }
        win_draw(w);
        return;
    }
    if (sym == XKB_KEY_space || sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
        int i = w->focus;
        // Enter with nothing focused presses the main button, as in a dialog.
        if (i < 0 && sym != XKB_KEY_space) for (int k = 0; k < w->nctl; k++) if (w->ctl[k].main && !w->ctl[k].hidden) i = k;
        win_use(w, i);
        if (w->open) win_draw(w);
    }
}
// Maps the window. 0 ok, 1 when there is no compositor to show it on.
static int win_open(Win *w) {
    if (w->open) return 0;
    w->hover = -1; w->down = -1; w->focus = -1; w->keys = 0;
    if (g_hidden()) { w->open = 1; w->cw = w->w; w->ch = w->h; return 0; }
    if (rl_ensure() || !rl_wm_base) return 1;
    w->head = rl_decoration ? 0 : WIN_HEAD; w->close_hover = 0;
    w->cw = w->w; w->ch = w->h + w->head;
    w->configured = 0; w->dirty = 0; w->frame_cb = NULL;
    w->hover = -1; w->down = -1; w->focus = -1;
    w->surf = wl_compositor_create_surface(rl_comp);
    w->xs = xdg_wm_base_get_xdg_surface(rl_wm_base, w->surf);
    xdg_surface_add_listener(w->xs, &xs_listener, w);
    w->top = xdg_surface_get_toplevel(w->xs);
    xdg_toplevel_add_listener(w->top, &top_listener, w);
    xdg_toplevel_set_title(w->top, w->title);
    // KDE draws a title bar only when asked. (Hyprland and sway have none to give.)
    if (rl_decoration && !rl_wlroots()) {
        w->deco = zxdg_decoration_manager_v1_get_toplevel_decoration(rl_decoration, w->top);
        zxdg_toplevel_decoration_v1_set_mode(w->deco, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
    }
    xdg_toplevel_set_app_id(w->top, "org.arenzana.redeye");
    // A fixed size: tiling compositors float such windows instead of stretching them.
    xdg_toplevel_set_min_size(w->top, w->w, w->h + w->head);
    xdg_toplevel_set_max_size(w->top, w->w, w->h + w->head);
    rl_input_add(w->surf, win_pointer, win_key, w, "default");
    wl_surface_commit(w->surf);
    w->open = 1;
    wl_display_flush(rl_dpy);
    return 0;
}
static void win_close(Win *w) {
    if (!w->open) return;
    w->open = 0;
    if (!w->surf) return;
    rl_input_remove(w->surf);
    if (w->frame_cb) { wl_callback_destroy(w->frame_cb); w->frame_cb = NULL; }
    if (w->deco) { zxdg_toplevel_decoration_v1_destroy(w->deco); w->deco = NULL; }
    xdg_toplevel_destroy(w->top);
    xdg_surface_destroy(w->xs);
    wl_surface_destroy(w->surf);
    w->top = NULL; w->xs = NULL; w->surf = NULL;
    wl_display_flush(rl_dpy);
}
static Ctl *win_add(Win *w, int kind, double x, double y, double cw, double ch, const char *label, uint32_t action, int main) {
    Ctl *c = &w->ctl[w->nctl++];
    memset(c, 0, sizeof *c);
    c->kind = kind; c->x = x; c->y = y; c->w = cw; c->h = ch; c->action = action; c->main = main;
    snprintf(c->label, sizeof c->label, "%s", label);
    return c;
}

// ---------------------------------------------------------------------------------------------
// Settings

static struct {
    Win win;
    int built;
    int copy, save, login, icon, loupe, agents, update, history;
    char folder[1024];
    char line[1200], where[160];
    int keys;                    // the desktop hands out the shortcut: a key and Change, not a config line
    uint64_t copied_at;
    Ctl *c_loupe, *c_agents, *c_copy, *c_save, *c_login, *c_icon, *c_update, *c_history, *c_bind, *c_ext;
    int ext;                     // the GNOME extension: RL_EXT_*
} st = { .copy = 1, .icon = 1, .loupe = 1, .update = 1, .history = 1 };

#define SET_W 520
#define SET_IN (SET_W - 72)
// Where things sit, worked out from the text in the current language (longer in German and
// French than in English), so nothing is clipped or overlaps.
static struct {
    int roomy;
    double cap_y, intro_y, key_y, box_y, box_h, note_y, loupe_y, icon_y, update_y, ext_y, line1, after_y, folder_y, folder_w, kept_y, line2, system_y, line3;
    char key_text[400];
} sl;
static void hline(cairo_t *cr, double y) {
    rgb(cr, C_LINE);
    cairo_rectangle(cr, 36, y, SET_IN, 1);
    cairo_fill(cr);
}
#define ICON_NOTE "When hidden, open Redeye again from your launcher to get back to Settings"
#define UPDATE_NOTE "Off: only when you choose Check for Updates"
static double note_height(const char *english) { return text_size(T(english), SANS, 12, PANGO_WEIGHT_NORMAL, SET_IN - 24, 0, 2, NULL); }
static const char *ext_note(int state) {
    switch (state) {
    case RL_EXT_OTHER_GNOME: return "Not made for this version of GNOME yet.";
    case RL_EXT_STOPPED: return "Extensions are turned off in GNOME. Turn them on in its Extensions app first.";
    case RL_EXT_LOG_OUT: return "Log out and back in to finish.";
    case RL_EXT_OLD: return "GNOME still runs the extension of another Redeye version. Log out and back in to change that.";
    case RL_EXT_ON: return "On. Scrolling capture, picking a window and the never list work.";
    default: return "Tells Redeye which windows are open and puts its own in place: for scrolling capture, for picking a window, and for agents while there is a never list.";
    }
}
static void settings_paint(Win *w, cairo_t *cr) {
    (void)w;
    text(cr, T("Settings"), 36, 36, SANS, 22, PANGO_WEIGHT_SEMIBOLD, C_TEXT, 0, 0, 0, NULL);
    char about[64];
    snprintf(about, sizeof about, g_version[0] ? "Redeye %s" : "Redeye", g_version);
    double aw = text_width(about, SANS, 12, PANGO_WEIGHT_MEDIUM);
    text(cr, about, SET_W - 36 - aw, 46, SANS, 12, PANGO_WEIGHT_MEDIUM, C_DIM, 0, 0, 0, NULL);

    text(cr, T("Capture"), 36, sl.cap_y, SANS, 12, PANGO_WEIGHT_SEMIBOLD, C_DIM, 0, 0, 0, NULL);
    text(cr, T("Capture an area, a window or the whole screen"), 36, sl.intro_y, SANS, 14, PANGO_WEIGHT_NORMAL, C_TEXT, SET_IN, 0, 2, NULL);
    text(cr, sl.key_text, 36, sl.key_y, SANS, 12, PANGO_WEIGHT_NORMAL, C_DIM, SET_IN, 0, 2, NULL);
    double bw = st.c_bind->x - 8 - 36;
    rounded(cr, 36.5, sl.box_y + 0.5, bw - 1, sl.box_h - 1, 6);
    rgb(cr, C_WELL); cairo_fill_preserve(cr);
    rgb(cr, C_LINE); cairo_set_line_width(cr, 1); cairo_stroke(cr);
    double lh = text_size(st.line, MONO, 11.5, PANGO_WEIGHT_NORMAL, bw - 20, 2, 2, NULL);
    text(cr, st.line, 46, sl.box_y + (sl.box_h - lh) / 2, MONO, 11.5, PANGO_WEIGHT_NORMAL, C_SOFT, bw - 20, 2, 2, NULL);
    if (sl.roomy) text(cr, T("Off: only the crosshair pointer"), 60, sl.loupe_y, SANS, 12, PANGO_WEIGHT_NORMAL, C_DIM, SET_IN - 24, 0, 2, NULL);
    text(cr, T("Agent requests take the whole screen at once: no card, no picking. Still logged."), 60, sl.note_y, SANS, 12,
         PANGO_WEIGHT_NORMAL, C_DIM, SET_IN - 24, 0, 2, NULL);
    hline(cr, sl.line1);

    text(cr, T("After capture"), 36, sl.after_y, SANS, 12, PANGO_WEIGHT_SEMIBOLD, C_DIM, 0, 0, 0, NULL);
    char shown[1024];
    size_t hl = strlen(home());
    if (hl > 0 && !strncmp(st.folder, home(), hl) && (st.folder[hl] == '/' || st.folder[hl] == 0)) snprintf(shown, sizeof shown, "~%s", st.folder + hl);
    else snprintf(shown, sizeof shown, "%s", st.folder);
    text(cr, shown, 60, sl.folder_y, SANS, 13, PANGO_WEIGHT_NORMAL, C_DIM, sl.folder_w, 1, 0, NULL);
    text(cr, T("On this computer only, for Screenshot History. Turning it off deletes them."), 60, sl.kept_y, SANS, 12,
         PANGO_WEIGHT_NORMAL, C_DIM, SET_IN - 24, 0, 2, NULL);
    hline(cr, sl.line2);

    text(cr, T("System"), 36, sl.system_y, SANS, 12, PANGO_WEIGHT_SEMIBOLD, C_DIM, 0, 0, 0, NULL);
    if (sl.roomy) text(cr, T(ICON_NOTE), 60, sl.icon_y, SANS, 12, PANGO_WEIGHT_NORMAL, C_DIM, SET_IN - 24, 0, 2, NULL);
    if (sl.roomy && !st.c_update->hidden) text(cr, T(UPDATE_NOTE), 60, sl.update_y, SANS, 12, PANGO_WEIGHT_NORMAL, C_DIM, SET_IN - 24, 0, 2, NULL);
    if (!st.c_ext->hidden) text(cr, T(ext_note(st.ext)), 60, sl.ext_y, SANS, 12, PANGO_WEIGHT_NORMAL, C_DIM, SET_IN - 24, 0, 2, NULL);
    hline(cr, sl.line3);
}
static void settings_sync(void) {
    if (!st.built) return;
    st.c_loupe->on = st.loupe; st.c_agents->on = st.agents; st.c_copy->on = st.copy; st.c_save->on = st.save;
    if (!st.c_ext->hidden) st.ext = rl_ext_state(g_version);
    st.c_ext->on = st.ext >= RL_EXT_STOPPED;
    st.c_login->on = st.login; st.c_icon->on = st.icon; st.c_update->on = st.update; st.c_history->on = st.history;
    if (st.keys) {
        const char *key = rl_keys_text();
        snprintf(st.line, sizeof st.line, "%s", *key ? key : T("Not set"));
        snprintf(st.c_bind->label, sizeof st.c_bind->label, "%s", *key ? T("Change…") : T("Set Shortcut…"));
    } else snprintf(st.c_bind->label, sizeof st.c_bind->label, "%s", (st.copied_at && now_ms() - st.copied_at < 4000) ? T("Copied") : T("Copy"));
}
static void settings_closed(Win *w) { win_close(w); }
static Ctl *settings_check(Win *w, double y, const char *english, uint32_t action) {
    const char *label = T(english);
    double lw = ceil(text_width(label, SANS, 14, PANGO_WEIGHT_NORMAL)) + 30;
    return win_add(w, CTL_CHECK, 36, y, lw > SET_IN ? SET_IN : lw, 28, label, action, 0);
}
static void settings_build(void) {
    if (st.built) return;
    Win *w = &st.win;
    w->w = SET_W; w->title = T("Redeye Settings");
    w->paint = settings_paint; w->closed = settings_closed;
    bind_line(st.line, sizeof st.line, st.where, sizeof st.where);
    st.keys = rl_keys_offered();
    if (st.keys) snprintf(sl.key_text, sizeof sl.key_text, "%s", T("This shortcut captures from anywhere. Your desktop keeps it and asks you before it changes."));
    else snprintf(sl.key_text, sizeof sl.key_text, T("Your compositor owns global keys. For a key, add this line to %s:"), st.where);

    // On a short display the window has no room for every explanation.
    sl.roomy = 1;
    if (rl_ensure() == 0) st.ext = rl_ext_state(g_version);
    if (rl_ensure() == 0) for (int i = 0; i < rl_nout; i++) if (rl_out[i].lh < (st.ext ? 1040 : 940)) sl.roomy = 0;
    double y = 88;
    sl.cap_y = y; y += 24;
    sl.intro_y = y;
    y += text_size(T("Capture an area, a window or the whole screen"), SANS, 14, PANGO_WEIGHT_NORMAL, SET_IN, 0, 2, NULL) + 8;
    sl.key_y = y;
    y += text_size(sl.key_text, SANS, 12, PANGO_WEIGHT_NORMAL, SET_IN, 0, 2, NULL) + 8;
    // The Copy button says "Copied" for a moment: wide enough for both words.
    double cw = fmax(button_width(T("Copy")), button_width(T("Copied")));
    if (st.keys) cw = fmax(button_width(T("Change…")), button_width(T("Set Shortcut…")));
    sl.box_y = y; sl.box_h = 50;
    st.c_bind = win_add(w, CTL_BUTTON, SET_W - 36 - cw, y + 9, cw, BTN_H, T("Copy"), st.keys ? LOCAL_KEYS : LOCAL_COPY_BIND, 0);
    y += sl.box_h + 12;
    st.c_loupe = settings_check(w, y, "Show the magnifier while picking", ACT_LOUPE); y += sl.roomy ? 30 : 28;
    if (sl.roomy) { sl.loupe_y = y; y += note_height("Off: only the crosshair pointer") + 6; }
    st.c_agents = settings_check(w, y, "Let agents capture without asking", ACT_AGENTS_FREE); y += 30;
    sl.note_y = y;
    y += text_size(T("Agent requests take the whole screen at once: no card, no picking. Still logged."), SANS, 12,
                   PANGO_WEIGHT_NORMAL, SET_IN - 24, 0, 2, NULL) + 14;
    sl.line1 = y; y += 16;
    sl.after_y = y; y += 22;
    st.c_copy = settings_check(w, y, "Copy to clipboard", ACT_COPY); y += 30;
    st.c_save = settings_check(w, y, "Also save a file every time", ACT_SAVE); y += 32;
    double ow = button_width(T("Open")), chw = button_width(T("Choose…"));
    win_add(w, CTL_BUTTON, SET_W - 36 - ow - 8 - chw, y, chw, BTN_H, T("Choose…"), ACT_CHOOSE, 0);
    win_add(w, CTL_BUTTON, SET_W - 36 - ow, y, ow, BTN_H, T("Open"), ACT_OPEN, 0);
    sl.folder_y = y + 7; sl.folder_w = SET_W - 36 - ow - 8 - chw - 12 - 60;
    y += BTN_H + 8;
    st.c_history = settings_check(w, y, "Keep the last 20 screenshots", ACT_HISTORY_KEEP); y += 30;
    sl.kept_y = y;
    y += text_size(T("On this computer only, for Screenshot History. Turning it off deletes them."), SANS, 12,
                   PANGO_WEIGHT_NORMAL, SET_IN - 24, 0, 2, NULL) + 14;
    sl.line2 = y; y += 16;
    sl.system_y = y; y += 22;
    st.c_login = settings_check(w, y, "Start Redeye at login", ACT_LOGIN); y += 28;
    st.c_icon = settings_check(w, y, "Show Redeye in the tray", ACT_ICON); y += sl.roomy ? 30 : 28;
    if (sl.roomy) { sl.icon_y = y; y += note_height(ICON_NOTE) + 6; }
    // Only a copy that updates itself has the choice; a package manager's copy does not.
    uint8_t plat[32];
    st.c_update = settings_check(w, y, "Update automatically", ACT_AUTO_UPDATE);
    if (redeye_update_platform(plat, sizeof plat) > 0) {
        y += sl.roomy ? 30 : 28;
        if (sl.roomy) { sl.update_y = y; y += note_height(UPDATE_NOTE) + 6; }
    }
    else st.c_update->hidden = 1;
    // On GNOME only. Room for the longest of its notes: they change while the window is open.
    st.c_ext = settings_check(w, y, "Use Redeye's GNOME extension", LOCAL_EXTENSION);
    if (st.ext == RL_EXT_NONE) st.c_ext->hidden = 1;
    else {
        st.c_ext->y = y; y += 30;
        sl.ext_y = y;
        double most = 0;
        for (int i = RL_EXT_OTHER_GNOME; i <= RL_EXT_ON; i++) most = fmax(most, note_height(ext_note(i)));
        y += most + 6;
    }
    y += 6;
    sl.line3 = y; y += 14;
    const char *guide = T("Show Welcome Guide");
    win_add(w, CTL_BUTTON, 36, y, button_width(guide), BTN_H, guide, ACT_GUIDE, 0);
    y += BTN_H + 14;
    w->h = (int)ceil(y);
    st.built = 1;
    win_debug(w);
}
static void settings_refresh(void) {
    settings_sync();
    const char *shot = getenv("REDEYE_SETTINGS_SNAPSHOT");
    if (shot && st.win.open) win_snapshot(&st.win, shot);
    if (st.win.open) win_draw(&st.win);
}

// Opens Settings, or leaves it as it is when already open. 0 ok, 1 when it cannot be shown.
int32_t redeye_settings_open(void) {
    settings_build();
    if (win_open(&st.win) != 0) return 1;
    settings_refresh();
    return 0;
}
void redeye_settings_close(void) { win_close(&st.win); }
void redeye_settings_flag(uint32_t which, int32_t on) {
    if (which == 1) st.loupe = on != 0;
    if (which == 2) st.agents = on != 0;
    if (which == 3) st.update = on != 0;
    if (which == 4) st.history = on != 0;
    settings_refresh();
}

static int32_t autostart_enabled(void);
void redeye_menu_state(int32_t copy, int32_t save, int32_t login, int32_t allowed, const uint8_t *folder, size_t len) {
    (void)allowed;
    char f[1024];
    if (len >= sizeof f) len = sizeof f - 1;
    memcpy(f, folder, len); f[len] = 0;
    int changed = st.copy != (copy != 0) || st.save != (save != 0) || st.login != (login != 0) || strcmp(st.folder, f) != 0;
    st.copy = copy != 0; st.save = save != 0; st.login = login != 0;
    snprintf(st.folder, sizeof st.folder, "%s", f);
    // Always redrawn when a snapshot is asked for; otherwise only when something moved.
    if (changed || getenv("REDEYE_SETTINGS_SNAPSHOT") || (st.copied_at && st.win.open)) settings_refresh();
}

// ---------------------------------------------------------------------------------------------
// The first-run walkthrough. On Linux there is no permission to grant, so the core goes from
// Welcome straight to Ready; the Mac wording in the cards is swapped here.

static struct {
    Win win;
    int built, index, check_on;
    char title[200], body[1200], check[96];
    char line[1200], where[160];
    int keys;                    // as in Settings: a button for the shortcut, not a line to copy
    Ctl *c_primary, *c_secondary, *c_check, *c_key;
} ob;

#define OB_W 560
#define OB_IN (OB_W - 88)
// The two cards Linux shows, in its own words: the key belongs to the compositor and Redeye
// sits in the tray. The core sends the Mac's English; these replace it before translation.
#define MAC_WELCOME "Press \u2318\u21e72 anywhere. The screen freezes: drag an area, click a window, or press Space for the whole screen. The shot is on your clipboard at once.\n\nNo sign-in and no cloud: Redeye lives in the menu bar and your shots stay on this computer."
#define LINUX_WELCOME "Press your Redeye key anywhere. The screen freezes: drag an area, click a window, or press Space for the whole screen. The shot is on your clipboard at once.\n\nNo sign-in and no cloud: Redeye lives in the tray and your shots stay on this computer."
#define MAC_READY "\u2318\u21e72 captures from anywhere. Esc or a right click cancels.\n\nThe menu bar item has the rest: where shots are saved, and whether they are copied."
#define LINUX_READY "Your Redeye key captures from anywhere. Esc or a right click cancels.\n\nThe tray item has the rest: where shots are saved, and whether they are copied."

// The card's body as shown: translated, and on the last card followed by where the key line goes.
static void onboard_body(const char *english, int with_line, char *out, size_t cap) {
    if (!strcmp(english, MAC_WELCOME)) english = LINUX_WELCOME;
    else if (!strcmp(english, MAC_READY)) english = LINUX_READY;
    size_t n = (size_t)snprintf(out, cap, "%s", T(english));
    if (with_line && !ob.keys && n + 4 < cap) {
        n += (size_t)snprintf(out + n, cap - n, "\n\n");
        snprintf(out + n, cap - n, T("For a key, add this line to %s:"), ob.where);
    }
}
// The height of the text part of a card, from the top of the title to the end of the body
// (and the key line's box).
static double onboard_text_height(const char *title, const char *body, int with_line) {
    double h = text_size(title, SANS, 26, PANGO_WEIGHT_SEMIBOLD, OB_IN, 0, 0, NULL) + 14;
    h += text_size(body, SANS, 14.5, PANGO_WEIGHT_NORMAL, OB_IN, 0, 4, NULL) + 12;
    if (with_line) h += 34;
    return h;
}
static void onboard_paint(Win *w, cairo_t *cr) {
    (void)w;
    draw_mark(cr, 44, 48, 56, C_TEXT);
    // Where you are: two short lines on Linux (Welcome, Ready), the current one red.
    int at = ob.index == 0 ? 0 : 1;
    for (int i = 0; i < 2; i++) {
        rgb(cr, i == at ? C_RED : C_EDGE);
        rounded(cr, 44 + i * 38, 132, 32, 3, 1.5);
        cairo_fill(cr);
    }
    char count[48];
    snprintf(count, sizeof count, T("%d of 2"), at + 1);
    text(cr, count, 44 + 2 * 38 + 6, 125, SANS, 12, PANGO_WEIGHT_NORMAL, C_DIM, 0, 0, 0, NULL);
    double y = 156;
    y += text(cr, ob.title, 44, y, SANS, 26, PANGO_WEIGHT_SEMIBOLD, C_TEXT, OB_IN, 0, 0, NULL) + 14;
    y += text(cr, ob.body, 44, y, SANS, 14.5, PANGO_WEIGHT_NORMAL, C_SOFT, OB_IN, 0, 4, NULL) + 12;
    if (ob.index != 0 && !ob.keys) {
        rounded(cr, 44.5, y + 0.5, OB_IN - 1, 33, 6);
        rgb(cr, C_WELL); cairo_fill_preserve(cr);
        rgb(cr, C_LINE); cairo_set_line_width(cr, 1); cairo_stroke(cr);
        text(cr, ob.line, 54, y + 9, MONO, 11.5, PANGO_WEIGHT_NORMAL, C_SOFT, OB_IN - 20, 1, 0, NULL);
    }
}
static void onboard_used(Win *w, int i) {
    (void)w;
    Ctl *c = &ob.win.ctl[i];
    if (c->action == LOCAL_KEYS) rl_keys_change(); else redeye_post_action(c->action, 0);
}
static void onboard_closed(Win *w) { (void)w; redeye_post_action(ONB_BASE + ONB_CLOSE, 0); }

// Whether the checkbox and the two buttons of the last card fit on one row in this language.
static int onboard_one_row(void) {
    double need = ceil(text_width(T("Start Redeye at login"), SANS, 14, PANGO_WEIGHT_NORMAL)) + 30 + 16
                + button_width(T("Done")) + 8 + 10 + button_width(T("Try a Capture")) + 8;
    return need <= OB_IN;
}
int32_t redeye_onboard_open(void) {
    if (!ob.built) {
        Win *w = &ob.win;
        bind_line(ob.line, sizeof ob.line, ob.where, sizeof ob.where);
        ob.keys = rl_keys_offered();
        // The window is as tall as its tallest card needs in the current language.
        char body[1600];
        onboard_body(MAC_WELCOME, 0, body, sizeof body);
        double tall = onboard_text_height(T("Screenshots, without accounts"), body, 0);
        onboard_body(MAC_READY, 1, body, sizeof body);
        double ready = onboard_text_height(T("You are set"), body, 1) + (onboard_one_row() ? 0 : 36);
        if (ready > tall) tall = ready;
        double h = 156 + tall + 28 + 36 + 32;
        w->w = OB_W; w->h = (int)ceil(h < 500 ? 500 : h); w->title = T("Welcome to Redeye");
        w->paint = onboard_paint; w->closed = onboard_closed; w->used = onboard_used;
        ob.c_check = win_add(w, CTL_CHECK, 44, w->h - 34 - 30, 260, 28, "", ONB_BASE + ONB_CHECK, 0);
        ob.c_secondary = win_add(w, CTL_BUTTON, 0, w->h - 32 - 36, 10, 36, "", ONB_BASE + ONB_SECONDARY, 0);
        ob.c_primary = win_add(w, CTL_BUTTON, 0, w->h - 32 - 36, 10, 36, "", ONB_BASE + ONB_PRIMARY, 1);
        ob.c_key = win_add(w, CTL_BUTTON, 44, 300, 10, 32, "", LOCAL_KEYS, 0);
        ob.c_key->hidden = 1;
        ob.built = 1;
    }
    return win_open(&ob.win);
}
static void onboard_key(void) {
    ob.c_key->hidden = !(ob.keys && ob.index != 0);
    const char *key = rl_keys_text();
    if (*key) snprintf(ob.c_key->label, sizeof ob.c_key->label, "%s", key);
    else snprintf(ob.c_key->label, sizeof ob.c_key->label, "%s", T("Set Shortcut…"));
    ob.c_key->w = button_width(ob.c_key->label);
}
static void onboard_label(Ctl *c, const uint8_t *p, size_t n) {
    char english[160];
    snprintf(english, sizeof english, "%.*s", (int)n, (const char *)p);
    snprintf(c->label, sizeof c->label, "%s", n ? T(english) : "");
}
void redeye_onboard_show(uint32_t index, const uint8_t *title, size_t title_len, const uint8_t *body, size_t body_len,
                         const uint8_t *primary, size_t primary_len, const uint8_t *secondary, size_t secondary_len,
                         const uint8_t *check, size_t check_len, int32_t check_on) {
    if (!ob.built) return;
    ob.index = (int)index;
    char english[1600];
    snprintf(english, sizeof english, "%.*s", (int)title_len, (const char *)title);
    snprintf(ob.title, sizeof ob.title, "%s", T(english));
    snprintf(english, sizeof english, "%.*s", (int)body_len, (const char *)body);
    onboard_body(english, index != 0, ob.body, sizeof ob.body);
    onboard_key();
    if (ob.keys && ob.index != 0) ob.c_key->y = 156 + onboard_text_height(ob.title, ob.body, 0);
    onboard_label(ob.c_primary, primary, primary_len);
    onboard_label(ob.c_secondary, secondary, secondary_len);
    onboard_label(ob.c_check, check, check_len);
    ob.c_check->hidden = check_len == 0;
    ob.c_check->on = check_on != 0;
    ob.c_secondary->hidden = secondary_len == 0;
    double pw = button_width(ob.c_primary->label) + 8, sw = button_width(ob.c_secondary->label) + 8;
    ob.c_primary->w = pw; ob.c_primary->x = OB_W - 44 - pw;
    ob.c_secondary->w = sw; ob.c_secondary->x = ob.c_primary->x - 10 - sw;
    // The checkbox shares the buttons' row when there is room, and sits above it when not.
    double cw = ceil(text_width(ob.c_check->label, SANS, 14, PANGO_WEIGHT_NORMAL)) + 30;
    double left = (ob.c_secondary->hidden ? ob.c_primary->x : ob.c_secondary->x) - 16;
    ob.c_check->w = cw > OB_IN ? OB_IN : cw;
    ob.c_check->y = (44 + cw <= left) ? ob.win.h - 34 - 30 : ob.win.h - 32 - 36 - 36;
    if (ob.win.focus >= 0 && ob.win.ctl[ob.win.focus].hidden) ob.win.focus = -1;
    win_debug(&ob.win);
    if (ob.win.open) win_draw(&ob.win);
}
void redeye_onboard_close(void) { win_close(&ob.win); }
int32_t redeye_onboard_snapshot(const uint8_t *path, size_t len) {
    if (!ob.built || len >= 1024) return 1;
    char p[1024];
    memcpy(p, path, len); p[len] = 0;
    return win_snapshot(&ob.win, p);
}
void redeye_open_privacy_settings(void) {}
static void tray_stop(void);
void redeye_relaunch(void);   // with the updater, at the end of this file
int32_t redeye_display_count(void);   // reads the displays again

// ---------------------------------------------------------------------------------------------
// The corner previews: small layer-shell surfaces at the bottom left of the display their shot came
// from, a new one above the ones already there. They never take the keyboard, and each stays until it
// is closed, used or dragged out. Without layer-shell (GNOME) they are ordinary small windows: at the
// same places with Redeye's extension, else wherever the desktop puts them.

#define TH_H 216
#define TH_LEAST 272
#define TH_ICON 40
#define TIP_MS 600               // how long the pointer rests on a button before its words appear
enum { ICON_SAVE = 1, ICON_FOLDER, ICON_PENCIL, ICON_CROSS };
typedef struct {
    uint32_t number;             // never 0; what an action in the queue goes by
    uint32_t out_id;             // the display, by the compositor's number: places in rl_out move
    int open, configured, dirty;
    int w;                       // TH_LEAST; the request step is wider when its words need it
    int mx, my;                  // from the left and the bottom of what panels leave free
    int lost, moves;             // the compositor took the surface away: it gets a new one
    uint64_t moved_at;
    struct wl_surface *surf;
    struct zwlr_layer_surface_v1 *layer;
    struct wp_viewport *view;
    RlPlain plain;
    struct wl_callback *frame_cb;
    uint8_t *png; size_t png_len;
    cairo_surface_t *image;      // small, for drawing
    char file[1100];
    char *saved;                 // where the shot was written already, or NULL
    Ctl ctl[3];
    int icon[3];                 // drawn in place of a label, with the words as a tooltip
    const char *words[3];
    uint64_t rest_at;            // since when the pointer is on a button whose words have not been shown, or 0
    int tip;                     // the button whose words are shown, or -1
    int hover, down;
    double down_x, down_y;
    int pressed_image;
    uint32_t press_serial;
} Thumb;
static Thumb **g_th;             // the oldest first
static int g_nth;
static uint32_t g_acted;         // the preview the last action given to the core came from, 0 for none
static int g_worked;             // memory was freed that the system can have back
static int g_away_shot, g_away_scroll;   // why the previews are out of sight
// The confirm step of an agent request: a preview of its own, in the process of the command.
static Thumb *g_ask;
static int g_answer;             // -1 waiting, 1 share, 0 cancel, -2 the question is gone and nobody answered it
static struct { struct wl_data_device *device; struct wl_data_source *source; struct wl_surface *icon; Thumb *t; } g_drag;

static int g_nhold;
static int thumbs_away(void) { return g_away_shot || g_away_scroll || g_nhold; }
static int thumb_place(const Thumb *t) {
    for (int i = 0; i < rl_nout; i++) if (rl_out[i].id == t->out_id && !rl_out[i].gone) return i;
    return -1;
}
static Thumb *thumb_by(uint32_t number) {
    for (int i = 0; number && i < g_nth; i++) if (g_th[i]->number == number) return g_th[i];
    return NULL;
}

typedef struct { const uint8_t *p; size_t n, at; } Reader;
static cairo_status_t png_read(void *closure, unsigned char *data, unsigned int length) {
    Reader *r = closure;
    if (r->at + length > r->n) return CAIRO_STATUS_READ_ERROR;
    memcpy(data, r->p + r->at, length);
    r->at += length;
    return CAIRO_STATUS_SUCCESS;
}
static void thumb_image_rect(const Thumb *t, double *x, double *y, double *w, double *h) { *x = 12; *y = 12; *w = t->w - 24; *h = TH_H - 24 - 44; }
// The icons are paths in a box of 16 points around the middle of a button. `s` is the pixels in a point:
// straight strokes are whole pixels wide and start on one, at any scale.
static void draw_icon(cairo_t *cr, int icon, const Ctl *c, double s) {
    double line = fmax(1, s < 1.25 ? 1.5 : round(1.5 * s)) / s, half = line / 2;
    double cx = (round((c->x + c->w / 2 - half) * s)) / s + half, cy = (round((c->y + c->h / 2 - half) * s)) / s + half;
#define PX(v) (round((v) * s) / s)
    cairo_save(cr);
    cairo_translate(cr, cx, cy);
    cairo_new_path(cr);
    rgb(cr, C_TEXT);
    cairo_set_line_width(cr, line);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    if (icon == ICON_SAVE) {          // an arrow down into a tray
        double x = PX(6), top = PX(-2), low = PX(6), r = 2.2;
        cairo_move_to(cr, -PX(3), top);
        cairo_arc_negative(cr, -x + r, top + r, r, 1.5 * M_PI, M_PI);
        cairo_arc_negative(cr, -x + r, low - r, r, M_PI, M_PI / 2);
        cairo_arc_negative(cr, x - r, low - r, r, M_PI / 2, 0);
        cairo_arc_negative(cr, x - r, top + r, r, 0, -M_PI / 2);
        cairo_line_to(cr, PX(3), top);
        cairo_move_to(cr, 0, PX(-7)); cairo_line_to(cr, 0, PX(2.5));
        cairo_move_to(cr, -2.8, PX(2.5) - 2.8); cairo_line_to(cr, 0, PX(2.5)); cairo_line_to(cr, 2.8, PX(2.5) - 2.8);
    } else if (icon == ICON_FOLDER) {
        double x = PX(6.5), top = PX(-5), lid = PX(-3), low = PX(5), r = 1.6;
        cairo_arc(cr, -x + r, top + r, r, M_PI, 1.5 * M_PI);
        cairo_line_to(cr, -2, top);
        cairo_line_to(cr, -2 + (lid - top), lid);
        cairo_arc(cr, x - r, lid + r, r, -M_PI / 2, 0);
        cairo_arc(cr, x - r, low - r, r, 0, M_PI / 2);
        cairo_arc(cr, -x + r, low - r, r, M_PI / 2, M_PI);
        cairo_close_path(cr);
    } else if (icon == ICON_PENCIL) {   // its point at the bottom left
        cairo_rotate(cr, M_PI / 4);
        cairo_move_to(cr, 0, 8.4);
        cairo_line_to(cr, -2.1, 4.6); cairo_line_to(cr, -2.1, -5.6);
        cairo_arc(cr, -0.9, -6.3, 1.2, M_PI, 1.5 * M_PI); cairo_arc(cr, 0.9, -6.3, 1.2, -M_PI / 2, 0);
        cairo_line_to(cr, 2.1, 4.6);
        cairo_close_path(cr);
        cairo_move_to(cr, -2.1, -3.6); cairo_line_to(cr, 2.1, -3.6);
    } else {
        cairo_move_to(cr, -4.8, -4.8); cairo_line_to(cr, 4.8, 4.8);
        cairo_move_to(cr, 4.8, -4.8); cairo_line_to(cr, -4.8, 4.8);
    }
#undef PX
    cairo_stroke(cr);
    cairo_restore(cr);
}
// The words of a button, above it. Within the window: gone from the screen whenever the preview is.
static void draw_tip(cairo_t *cr, const Thumb *t) {
    const Ctl *c = &t->ctl[t->tip];
    double tw = 0, th = text_size(t->words[t->tip], SANS, 12.5, PANGO_WEIGHT_NORMAL, t->w - 16 - 20, 0, 0, &tw);
    double w = ceil(tw) + 20, h = ceil(th) + 12, y = c->y - 6 - h;
    double x = round(fmax(8, fmin(c->x + c->w / 2 - w / 2, t->w - 8 - w)));
    rounded(cr, x + 0.5, y + 0.5, w - 1, h - 1, 6);
    rgb(cr, C_LINE); cairo_fill_preserve(cr);
    rgb(cr, C_EDGE); cairo_set_line_width(cr, 1); cairo_stroke(cr);
    text(cr, t->words[t->tip], x + 10, y + 6, SANS, 12.5, PANGO_WEIGHT_NORMAL, C_TEXT, t->w - 16 - 20, 0, 0, NULL);
}
static void thumb_render(const Thumb *t, cairo_t *cr, double scale) {
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    rounded(cr, 0.5, 0.5, t->w - 1, TH_H - 1, 12);
    rgb(cr, C_BG); cairo_fill_preserve(cr);
    rgb(cr, C_EDGE); cairo_set_line_width(cr, 1); cairo_stroke(cr);
    double bx, by, bw, bh;
    thumb_image_rect(t, &bx, &by, &bw, &bh);
    rounded(cr, bx, by, bw, bh, 6);
    rgb(cr, C_WELL); cairo_fill(cr);
    if (t->image) {
        double iw = 1, ih = 1, dx = 1, dy = 1;
        cairo_surface_get_device_scale(t->image, &dx, &dy);
        iw = cairo_image_surface_get_width(t->image) / dx; ih = cairo_image_surface_get_height(t->image) / dy;
        double k = fmin(1, fmin(bw / iw, bh / ih));
        cairo_save(cr);
        rounded(cr, bx, by, bw, bh, 6);
        cairo_clip(cr);
        cairo_translate(cr, bx + (bw - iw * k) / 2, by + (bh - ih * k) / 2);
        cairo_scale(cr, k, k);
        cairo_set_source_surface(cr, t->image, 0, 0);
        cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
        cairo_paint(cr);
        cairo_restore(cr);
    }
    for (int i = 0; i < 3; i++) {
        draw_ctl(cr, &t->ctl[i], t->hover == i, t->down == i, 0);
        if (t->icon[i]) draw_icon(cr, t->icon[i], &t->ctl[i], scale);
    }
    if (t->tip >= 0) draw_tip(cr, t);
}
// In pixels per point, fractions included where the compositor takes such a picture.
static double thumb_scale(const Thumb *t) {
    int on = thumb_place(t);
    double s = t->view && on >= 0 ? rl_output_scale(on) : draw_scale(on);
    return s < 1 ? 1 : s > 4 ? 4 : s;
}
static void thumb_frame_done(void *d, struct wl_callback *cb, uint32_t t);
static const struct wl_callback_listener thumb_frame_listener = { thumb_frame_done };
static void thumb_draw(Thumb *t) {
    if (!t->open || !t->configured || !t->surf) return;
    if (t->frame_cb) { t->dirty = 1; return; }
    // Out of sight is a clear picture on the same surface: its place, its order among the others and,
    // on GNOME, where the person moved it all stay.
    int away = thumbs_away() && t != g_ask;
    double scale = away ? 1 : thumb_scale(t);
    int bw = (int)lround(t->w * scale), bh = (int)lround(TH_H * scale);   // clear too: Hyprland loses what grows out of a smaller buffer
    cairo_surface_t *cs = NULL;
    Buf *b = buf_new(bw, bh, &cs);
    if (!b) return;
    if (!away) {
        cairo_t *cr = cairo_create(cs);
        cairo_scale(cr, scale, scale);
        thumb_render(t, cr, scale);
        cairo_destroy(cr);
    }
    cairo_surface_flush(cs);
    cairo_surface_destroy(cs);
    t->dirty = 0;
    struct wl_region *none = away ? wl_compositor_create_region(rl_comp) : NULL;
    wl_surface_set_input_region(t->surf, none);   // no region: all of it
    if (none) wl_region_destroy(none);
    if (t->view) wp_viewport_set_destination(t->view, t->w, TH_H); else wl_surface_set_buffer_scale(t->surf, (int32_t)scale);
    wl_surface_attach(t->surf, b->b, 0, 0);
    wl_surface_damage_buffer(t->surf, 0, 0, bw, bh);
    t->frame_cb = wl_surface_frame(t->surf);
    wl_callback_add_listener(t->frame_cb, &thumb_frame_listener, t);
    wl_surface_commit(t->surf);
    wl_display_flush(rl_dpy);
}
static void thumb_frame_done(void *d, struct wl_callback *cb, uint32_t at) {
    (void)at;
    Thumb *t = d;
    wl_callback_destroy(cb);
    t->frame_cb = NULL;
    if (t->dirty) thumb_draw(t);
}
static void thumb_ready(Thumb *t) {
    t->configured = 1;
    t->dirty = 1;
    if (!t->frame_cb) thumb_draw(t);
}
static void thumb_layer_configure(void *d, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h) {
    (void)w; (void)h;
    zwlr_layer_surface_v1_ack_configure(l, serial);
    thumb_ready(d);
}
static void thumb_drop(Thumb *t);
static void thumb_layer_closed(void *d, struct zwlr_layer_surface_v1 *l) {
    (void)l;
    Thumb *t = d;
    t->configured = 0;
    if (t == g_ask) { if (g_answer == -1) g_answer = -2; }   // taken away by the compositor: no answer
    else t->lost = 1;                                     // its display went: thumbs_settle finds another
}
static void thumb_sized(RlPlain *p, int w, int h) { (void)w; (void)h; thumb_ready((Thumb *)((char *)p - offsetof(Thumb, plain))); }
static void thumb_closed(RlPlain *p) {
    Thumb *t = (Thumb *)((char *)p - offsetof(Thumb, plain));
    if (t == g_ask) { if (g_answer == -1) g_answer = 0; }
    else thumb_drop(t);          // an ordinary window: the person closed it
}
static const struct zwlr_layer_surface_v1_listener thumb_layer_listener = { thumb_layer_configure, thumb_layer_closed };

// The surface goes; the preview itself can get another.
static void thumb_unmap(Thumb *t) {
    if (t->surf) rl_input_remove(t->surf);
    if (t->layer && t->configured) { t->configured = 0; rl_vanish(t->surf, t->view); }
    t->configured = 0;
    if (t->frame_cb) { wl_callback_destroy(t->frame_cb); t->frame_cb = NULL; }
    if (t->view) { wp_viewport_destroy(t->view); t->view = NULL; }
    if (t->layer) { zwlr_layer_surface_v1_destroy(t->layer); t->layer = NULL; }
    rl_plain_close(&t->plain);
    if (t->surf) { wl_surface_destroy(t->surf); t->surf = NULL; }
    if (rl_dpy) wl_display_flush(rl_dpy);
    t->hover = t->down = t->tip = -1; t->pressed_image = 0; t->rest_at = 0;
}

// Temporary copies whose preview is gone. A drop target may still be reading one: they stay a minute.
#define OLD_MS 60000
static struct { char *path; uint64_t at; } g_old[128];
static int g_nold;
static void old_add(const char *path) {
    if (!path[0]) return;
    if (g_nold == 128) { unlink(g_old[0].path); free(g_old[0].path); memmove(g_old, g_old + 1, sizeof g_old[0] * (size_t)--g_nold); }
    char *p = strdup(path);
    if (!p) { unlink(path); return; }
    utimensat(AT_FDCWD, path, NULL, 0);   // from when it counts, also for the next Redeye (thumb_dir)
    g_old[g_nold].path = p; g_old[g_nold++].at = now_ms();
}
// Removes those whose time is up. Milliseconds until the next one, -1 when there is none.
static int old_sweep(void) {
    uint64_t now = now_ms();
    while (g_nold && now - g_old[0].at >= OLD_MS) {
        unlink(g_old[0].path); free(g_old[0].path);
        memmove(g_old, g_old + 1, sizeof g_old[0] * (size_t)--g_nold);
    }
    return g_nold ? (int)(OLD_MS - (now - g_old[0].at)) + 20 : -1;
}
// Removes the temporary copies when Redeye quits. After an update they are left to the new Redeye.
static void thumb_forget(void) {
    for (int i = 0; i < g_nth; i++) if (g_th[i]->file[0]) { unlink(g_th[i]->file); g_th[i]->file[0] = 0; }
    for (int i = 0; i < g_nold; i++) unlink(g_old[i].path);
    g_nold = 0;
}
static void thumb_free(Thumb *t) {
    old_add(t->file);
    free(t->saved);
    free(t->png);
    if (t->image) cairo_surface_destroy(t->image);
    free(t);
}
static uint64_t clear_ms(void) { return getenv("REDEYE_UPDATE_URL") ? 3000 : 20000; }   // shorter for tests
static void thumbs_lay_out(void);
static void thumb_drop(Thumb *t) {
    if (!t->open) return;
    t->open = 0;
    for (int i = 0; i < g_nth; i++) if (g_th[i] == t) { memmove(g_th + i, g_th + i + 1, sizeof *g_th * (size_t)(--g_nth - i)); break; }
    thumb_unmap(t);
    g_worked = 1;
    if (g_drag.t != t) thumb_free(t);   // a drag in flight keeps the picture
    thumbs_lay_out();
    // The corner is clear: a good moment for an update, once it has stayed clear for a while.
    if (!g_nth) g_clear_at = now_ms() + clear_ms();
}

// Dragging a preview out hands the shot to another app, as a file and as PNG data.
// 0 when all of it is written.
static int write_all(int fd, const void *data, size_t len) {
    const uint8_t *p = data;
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, p + off, len - off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 1;
        off += (size_t)n;
    }
    return 0;
}
static void uri_for(const char *path, char *out, size_t cap) {
    size_t n = (size_t)snprintf(out, cap, "file://");
    for (const unsigned char *c = (const unsigned char *)path; *c && n + 4 < cap; c++) {
        if ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || strchr("/-._~", *c)) out[n++] = (char)*c;
        else n += (size_t)snprintf(out + n, cap - n, "%%%02X", *c);
    }
    out[n] = 0;
}
static void src_target(void *d, struct wl_data_source *s, const char *mime) { (void)d; (void)s; (void)mime; }
static void src_send(void *d, struct wl_data_source *s, const char *mime, int32_t fd) {
    (void)d; (void)s;
    signal(SIGPIPE, SIG_IGN);
    Thumb *t = g_drag.t;
    if (!t) { close(fd); return; }
    if (!strcmp(mime, "image/png")) rl_send_all(fd, t->png, t->png_len);
    else {
        char uri[3400];
        uri_for(t->file, uri, sizeof uri - 3);
        if (!strcmp(mime, "text/uri-list")) strcat(uri, "\r\n");
        rl_send_all(fd, uri, strlen(uri));
    }
    close(fd);
}
static Thumb *drag_end(void) {
    if (g_drag.source) { wl_data_source_destroy(g_drag.source); g_drag.source = NULL; }
    if (g_drag.icon) { wl_surface_destroy(g_drag.icon); g_drag.icon = NULL; }
    Thumb *t = g_drag.t;
    g_drag.t = NULL;
    if (t && !t->open) { thumb_free(t); t = NULL; }   // closed meanwhile
    return t;
}
static void src_cancelled(void *d, struct wl_data_source *s) { (void)d; (void)s; drag_end(); }
static void src_drop(void *d, struct wl_data_source *s) { (void)d; (void)s; }
static void src_finished(void *d, struct wl_data_source *s) { (void)d; (void)s; Thumb *t = drag_end(); if (t) thumb_drop(t); }
static void src_action(void *d, struct wl_data_source *s, uint32_t a) { (void)d; (void)s; (void)a; }
static const struct wl_data_source_listener src_listener = { src_target, src_send, src_cancelled, src_drop, src_finished, src_action };

// Redeye never takes drops. An offer the compositor announces is kept until the drag leaves our
// surface (releasing it earlier would end our own drag on some compositors).
static struct wl_data_offer *g_offer;
static void dev_offer(void *d, struct wl_data_device *dev, struct wl_data_offer *offer) {
    (void)d; (void)dev;
    if (g_offer) wl_data_offer_destroy(g_offer);
    g_offer = offer;
}
static void dev_enter(void *d, struct wl_data_device *dev, uint32_t serial, struct wl_surface *s, wl_fixed_t x, wl_fixed_t y, struct wl_data_offer *o) {
    (void)d; (void)dev; (void)serial; (void)s; (void)x; (void)y; (void)o;
}
static void dev_leave(void *d, struct wl_data_device *dev) {
    (void)d; (void)dev;
    if (g_offer) { wl_data_offer_destroy(g_offer); g_offer = NULL; }
}
static void dev_motion(void *d, struct wl_data_device *dev, uint32_t t, wl_fixed_t x, wl_fixed_t y) { (void)d; (void)dev; (void)t; (void)x; (void)y; }
static void dev_drop(void *d, struct wl_data_device *dev) { (void)d; (void)dev; }
static void dev_selection(void *d, struct wl_data_device *dev, struct wl_data_offer *o) {
    (void)d; (void)dev;
    if (o && o == g_offer) { wl_data_offer_destroy(g_offer); g_offer = NULL; }
}
static const struct wl_data_device_listener dev_listener = { dev_offer, dev_enter, dev_leave, dev_motion, dev_drop, dev_selection };

static void thumb_start_drag(Thumb *t) {
    if (!rl_data_mgr || !rl_seat || g_drag.source || !t->file[0]) return;
    if (!g_drag.device) {
        g_drag.device = wl_data_device_manager_get_data_device(rl_data_mgr, rl_seat);
        wl_data_device_add_listener(g_drag.device, &dev_listener, NULL);
    }
    g_drag.t = t;
    g_drag.source = wl_data_device_manager_create_data_source(rl_data_mgr);
    wl_data_source_add_listener(g_drag.source, &src_listener, NULL);
    wl_data_source_offer(g_drag.source, "text/uri-list");
    wl_data_source_offer(g_drag.source, "image/png");
    wl_data_source_offer(g_drag.source, "text/plain;charset=utf-8");
    if (wl_data_device_manager_get_version(rl_data_mgr) >= 3) wl_data_source_set_actions(g_drag.source, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
    // What follows the pointer: the shot at half the preview's size.
    g_drag.icon = wl_compositor_create_surface(rl_comp);
    wl_data_device_start_drag(g_drag.device, g_drag.source, t->surf, g_drag.icon, t->press_serial);
    if (t->image) {
        int iw = 124, ih = 80, scale = draw_scale(thumb_place(t));
        cairo_surface_t *cs = NULL;
        Buf *b = buf_new(iw * scale, ih * scale, &cs);
        if (b) {
            cairo_t *cr = cairo_create(cs);
            cairo_scale(cr, scale, scale);
            cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE); cairo_set_source_rgba(cr, 0, 0, 0, 0); cairo_paint(cr);
            cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
            double w0 = cairo_image_surface_get_width(t->image), h0 = cairo_image_surface_get_height(t->image);
            double k = fmin(iw / w0, ih / h0);
            cairo_translate(cr, (iw - w0 * k) / 2, (ih - h0 * k) / 2);
            cairo_scale(cr, k, k);
            cairo_set_source_surface(cr, t->image, 0, 0);
            cairo_paint_with_alpha(cr, 0.9);
            cairo_destroy(cr);
            cairo_surface_flush(cs); cairo_surface_destroy(cs);
            wl_surface_set_buffer_scale(g_drag.icon, scale);
            wl_surface_attach(g_drag.icon, b->b, 0, 0);
            wl_surface_damage_buffer(g_drag.icon, 0, 0, iw * scale, ih * scale);
            wl_surface_commit(g_drag.icon);
        }
    }
    wl_display_flush(rl_dpy);
    t->pressed_image = 0; t->down = -1;
}
static void thumb_act(Thumb *t, uint32_t action);
static void thumb_pointer(void *ud, int kind, double x, double y, uint32_t button, uint32_t serial) {
    Thumb *t = ud;
    int at = ctl_at(t->ctl, 3, x, y);
    int before_hover = t->hover, before_down = t->down, before_tip = t->tip;
    if (kind == RL_LEAVE) { t->hover = -1; t->down = -1; t->pressed_image = 0; }
    else if (kind == RL_ENTER) t->hover = at;
    else if (kind == RL_MOTION) {
        t->hover = at;
        if (t->pressed_image && hypot(x - t->down_x, y - t->down_y) >= 4) { thumb_start_drag(t); return; }
    } else if (kind == RL_DOWN && button == 0x110) {
        t->down = at; t->down_x = x; t->down_y = y; t->press_serial = serial;
        double bx, by, bw, bh;
        thumb_image_rect(t, &bx, &by, &bw, &bh);
        t->pressed_image = t != g_ask && at < 0 && x >= bx && x < bx + bw && y >= by && y < by + bh;
        // An ordinary window can be moved out of the way by what is not a button or the picture.
        if (t->plain.top && at < 0 && !t->pressed_image) xdg_toplevel_move(t->plain.top, rl_seat, serial);
    } else if (kind == RL_UP && button == 0x110) {
        int was = t->down;
        t->down = -1; t->pressed_image = 0;
        if (was >= 0 && was == at) { thumb_act(t, t->ctl[at].action); return; }
    }
    // The words come once per visit to a button, and not after a press.
    if (t->hover != before_hover) { t->tip = -1; t->rest_at = t->hover >= 0 && t->icon[t->hover] ? now_ms() : 0; }
    if (kind == RL_DOWN) { t->tip = -1; t->rest_at = 0; }
    if (t->open && (t->hover != before_hover || t->down != before_down || t->tip != before_tip)) thumb_draw(t);
}
// Shows the words of a button the pointer has rested on. Milliseconds until the next, -1 when there is none.
static int tips_sweep(void) {
    int next = -1;
    uint64_t now = now_ms();
    for (int i = 0; i < g_nth; i++) {
        Thumb *t = g_th[i];
        if (!t->rest_at || t->hover < 0) continue;
        if (now - t->rest_at >= TIP_MS) { t->rest_at = 0; t->tip = t->hover; thumb_draw(t); continue; }
        int left = (int)(TIP_MS - (now - t->rest_at)) + 5;
        if (next < 0 || left < next) next = left;
    }
    return next;
}

// A new preview with a copy of the PNG and a small picture of it for drawing. NULL when it cannot be read.
static Thumb *thumb_new(const uint8_t *png, size_t len) {
    Reader r = { png, len, 0 };
    cairo_surface_t *full = cairo_image_surface_create_from_png_stream(png_read, &r);
    Thumb *t = cairo_surface_status(full) == CAIRO_STATUS_SUCCESS ? calloc(1, sizeof *t) : NULL;
    if (t) t->png = malloc(len ? len : 1);
    if (!t || !t->png) { cairo_surface_destroy(full); free(t); return NULL; }
    memcpy(t->png, png, len);
    t->png_len = len;
    int on = rl_last_output >= 0 && rl_last_output < rl_nout ? rl_last_output : 0;
    if (rl_nout > 0) t->out_id = rl_out[on].id;
    t->hover = t->down = t->tip = -1;
    // Never larger than it is shown, at the density of the densest display (two for the picture of a test).
    double iw = cairo_image_surface_get_width(full), ih = cairo_image_surface_get_height(full);
    double dense = fmax(2, draw_scale(-1)), k = fmin(1, fmin(400 / iw, (TH_H - 68) / ih));
    int w = (int)fmax(1, ceil(iw * k * dense)), h = (int)fmax(1, ceil(ih * k * dense));
    if (w >= iw && h >= ih) { t->image = full; return t; }
    t->image = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    cairo_t *cr = cairo_create(t->image);
    cairo_scale(cr, w / iw, h / ih);
    cairo_set_source_surface(cr, full, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_destroy(full);
    cairo_surface_set_device_scale(t->image, dense, dense);
    return t;
}
static void thumb_button(Thumb *t, int i, double x, double w, const char *label, uint32_t action, int main) {
    t->ctl[i] = (Ctl){ CTL_BUTTON, x, TH_H - 12 - 28, w, 28, "", action, 0, main, 0 };
    snprintf(t->ctl[i].label, sizeof t->ctl[i].label, "%s", label);
}
static void thumb_icon(Thumb *t, int i, double x, int icon, const char *words, uint32_t action, int main) {
    thumb_button(t, i, x, TH_ICON, "", action, main);
    t->icon[i] = icon;
    t->words[i] = words;
}
static void thumb_write_snapshot(const Thumb *t, const char *path) {
    cairo_surface_t *cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, t->w * 2, TH_H * 2);
    cairo_t *cr = cairo_create(cs);
    cairo_scale(cr, 2, 2);
    thumb_render(t, cr, 2);
    cairo_destroy(cr);
    cairo_surface_write_to_png(cs, path);
    cairo_surface_destroy(cs);
}
// KDE puts a full-screen window over the top layer; the preview and the request have to be seen.
static uint32_t corner_layer(void) { return rl_wlroots() ? ZWLR_LAYER_SHELL_V1_LAYER_TOP : ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY; }
// What the panels leave free of each display. On GNOME, where the extension tells, also where that starts.
static struct { uint32_t id; int x, y, w, h; } g_room[RL_MAX_OUTPUTS];
static int g_placed;             // GNOME, with the extension: it puts the previews in their places
// Has GNOME put a preview at its place, now or as soon as it is there. The title is how it is known.
static int thumb_put(const Thumb *t, char *title, size_t cap) {
    char name[48];
    snprintf(name, sizeof name, "Redeye preview %u", t->number);
    int o = thumb_place(t);
    if (o < 0) o = 0;
    for (int i = 0; i < RL_MAX_OUTPUTS; i++) {
        if (g_room[i].id != rl_out[o].id || g_room[i].w <= 0) continue;
        if (!rl_shell_place(name, o, g_room[i].x + t->mx, g_room[i].y + g_room[i].h - t->my - TH_H)) return 0;
        if (title) snprintf(title, cap, "%s", name);
        return 1;
    }
    return 0;
}
// Puts a preview on screen, at the place thumbs_lay_out gave it.
static void thumb_map(Thumb *t) {
    int on = thumb_place(t);
    if (on < 0) on = 0;
    t->surf = wl_compositor_create_surface(rl_comp);
    if (rl_viewporter) t->view = wp_viewporter_get_viewport(rl_viewporter, t->surf);
    rl_input_add(t->surf, thumb_pointer, NULL, t, "default");
    t->configured = 0; t->dirty = 0; t->lost = 0;
    t->open = 1;
    if (!rl_layer_shell) {
        char title[48] = "Redeye";
        int placed = g_placed && thumb_put(t, title, sizeof title);
        rl_plain_open(&t->plain, t->surf, title, t->w, TH_H, NULL, placed, thumb_sized, thumb_closed);
        wl_display_flush(rl_dpy);
        return;
    }
    t->layer = zwlr_layer_shell_v1_get_layer_surface(rl_layer_shell, t->surf, rl_out[on].out, corner_layer(), "redeye-preview");
    zwlr_layer_surface_v1_add_listener(t->layer, &thumb_layer_listener, t);
    zwlr_layer_surface_v1_set_size(t->layer, (uint32_t)t->w, TH_H);
    zwlr_layer_surface_v1_set_anchor(t->layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
    zwlr_layer_surface_v1_set_margin(t->layer, 0, 0, t->my, t->mx);
    zwlr_layer_surface_v1_set_keyboard_interactivity(t->layer, 0);   // never takes the keyboard
    wl_surface_commit(t->surf);
    wl_display_flush(rl_dpy);
}

// A surface over all of what the panels leave free is told its size, and goes before anything is shown.
static void room_configure(void *d, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h) {
    (void)l; (void)serial;
    int i = *(int *)d;
    if (w > 0 && h > 0) { g_room[i].w = (int)w; g_room[i].h = (int)h; }
}
static void room_closed(void *d, struct zwlr_layer_surface_v1 *l) { (void)d; (void)l; }
static const struct zwlr_layer_surface_v1_listener room_listener = { room_configure, room_closed };
static void thumbs_measure(void) {
    if (!rl_layer_shell) {
        RlRoom r[RL_MAX_OUTPUTS];
        g_placed = rl_shell_rooms(r);
        memset(g_room, 0, sizeof g_room);
        for (int i = 0; g_placed && i < rl_nout; i++) {
            g_room[i].id = rl_out[i].id; g_room[i].x = r[i].x; g_room[i].y = r[i].y; g_room[i].w = r[i].w; g_room[i].h = r[i].h;
        }
        return;
    }
    struct wl_surface *surf[RL_MAX_OUTPUTS];
    struct zwlr_layer_surface_v1 *layer[RL_MAX_OUTPUTS];
    static int at[RL_MAX_OUTPUTS];
    for (int i = 0; i < rl_nout; i++) {
        at[i] = i;
        g_room[i].id = rl_out[i].id; g_room[i].w = (int)rl_out[i].lw; g_room[i].h = (int)rl_out[i].lh - 40;
        surf[i] = wl_compositor_create_surface(rl_comp);
        layer[i] = zwlr_layer_shell_v1_get_layer_surface(rl_layer_shell, surf[i], rl_out[i].out, corner_layer(), "redeye-room");
        zwlr_layer_surface_v1_add_listener(layer[i], &room_listener, &at[i]);
        zwlr_layer_surface_v1_set_anchor(layer[i], 15);
        wl_surface_commit(surf[i]);
    }
    int n = rl_nout;
    // Some compositors answer a little after the request.
    wl_display_roundtrip(rl_dpy);
    wl_display_roundtrip(rl_dpy);
    for (int i = 0; i < n; i++) { zwlr_layer_surface_v1_destroy(layer[i]); wl_surface_destroy(surf[i]); }
}

// From the bottom left upwards, then in columns to the right. When the display is full the last place
// is shared, the newest in front. The rest close up when one goes.
#define TH_EDGE 20
#define TH_GAP 10
static void thumbs_lay_out(void) {
    if (!rl_layer_shell && !g_placed) return;
    for (int o = 0; o < rl_nout; o++) {
        int rw = (int)rl_out[o].lw, rh = (int)rl_out[o].lh - 40;
        for (int i = 0; i < RL_MAX_OUTPUTS; i++) if (g_room[i].id == rl_out[o].id && g_room[i].w > 0) { rw = g_room[i].w; rh = g_room[i].h; }
        int x = TH_EDGE, y = TH_EDGE, widest = 0, first = 1, px = x, py = y;
        for (int i = 0; i < g_nth; i++) {
            Thumb *t = g_th[i];
            if (t->out_id != rl_out[o].id) continue;
            if (!first && y + TH_H + TH_GAP > rh) { x += widest + TH_GAP; y = TH_EDGE; widest = 0; }
            if (first || x + t->w + TH_GAP <= rw) {
                px = x; py = y;
                y += TH_H + TH_GAP;
                if (t->w > widest) widest = t->w;
            }
            first = 0;
            if (!rl_layer_shell) {   // always: GNOME moves windows itself when its displays change
                t->mx = px; t->my = py;
                if (t->surf && !thumb_put(t, NULL, 0)) { g_placed = 0; return; }
                continue;
            }
            if (t->mx == px && t->my == py) continue;
            t->mx = px; t->my = py;
            if (!t->layer) continue;
            zwlr_layer_surface_v1_set_margin(t->layer, 0, 0, py, px);
            wl_surface_commit(t->surf);
        }
    }
    if (rl_dpy) wl_display_flush(rl_dpy);
}

// A display that is unplugged takes its previews' surfaces along; they move to one that is left. Also
// after a display changed its size.
static uint64_t outputs_look(void) {
    uint64_t v = 1469598103934665603ull;
    for (int i = 0; i < rl_nout; i++) {
        const RlOutput *u = &rl_out[i];
        int64_t of[] = { u->id, u->gone, u->now_w, u->now_h, u->mode_w, u->mode_h, u->int_scale };
        for (size_t k = 0; k < sizeof of / sizeof *of; k++) v = (v ^ (uint64_t)of[k]) * 1099511628211ull;
    }
    return v;
}
static uint64_t g_looked;
static void thumbs_settle(void) {
    if (!g_nth) return;
    int lost = 0;
    for (int i = 0; i < g_nth; i++) lost += g_th[i]->lost;
    if (!lost && outputs_look() == g_looked) return;
    if (redeye_display_count() <= 0) return;   // none left: they come back with the next display
    g_looked = outputs_look();
    thumbs_measure();
    int moved = 0;
    for (int i = 0; i < g_nth; i++) {
        Thumb *t = g_th[i];
        if (thumb_place(t) < 0) { t->out_id = rl_out[0].id; moved = 1; }
        moved |= t->lost;
    }
    // A compositor that takes them away again and again gets a pause, not a fight.
    static uint64_t since; static int tries;
    uint64_t now = now_ms();
    if (now - since > 10000) { since = now; tries = 0; }
    if (moved && ++tries > 20) { for (int i = 0; i < g_nth; i++) g_th[i]->lost = 0; moved = 0; }
    thumbs_lay_out();
    if (!moved || !rl_layer_shell) return;
    // All of them again, in order, so that the newest is in front where a place is shared.
    for (int i = 0; i < g_nth; i++) if (g_th[i]->surf) { g_th[i]->configured = 0; thumb_unmap(g_th[i]); }
    for (int i = 0; i < g_nth; i++) thumb_map(g_th[i]);
}

// Out of sight for as long as a capture is made, or back. Waits until they are gone from the screen.
static void thumbs_apply(int was_away) {
    int away = thumbs_away();
    if (away == (was_away != 0)) return;
    for (int i = 0; i < g_nth; i++) {
        // Not after the frame before: a compositor sends none for what is covered or clear.
        if (g_th[i]->frame_cb) { wl_callback_destroy(g_th[i]->frame_cb); g_th[i]->frame_cb = NULL; }
        g_th[i]->tip = -1; g_th[i]->rest_at = 0;
        thumb_draw(g_th[i]);
    }
    for (uint64_t end = now_ms() + 100, now; away && (now = now_ms()) < end;) {
        int waiting = 0;
        for (int i = 0; i < g_nth; i++) waiting += g_th[i]->frame_cb != NULL;
        if (!waiting || rl_pump((int)(end - now)) < 0) break;
    }
}
void redeye_thumb_hide(int32_t on) {
    int was = thumbs_away();
    g_away_shot = on != 0;
    thumbs_apply(was);
}
int32_t redeye_thumb_count(void) { return g_nth; }
// The same while a scrolling capture runs in its own process: `pidfd` tells when it is over, whatever
// ended it.
static Scroll g_scrolls[4] = { { .fd = -1 }, { .fd = -1 }, { .fd = -1 }, { .fd = -1 } };
static sd_bus_message *g_asked;   // the command that waits for the action being done, or NULL
static void answer(sd_bus_message **asked, int how) {
    if (!*asked) return;
    sd_bus_reply_method_return(*asked, "i", how);
    sd_bus_flush(sd_bus_message_get_bus(*asked));
    *asked = sd_bus_message_unref(*asked);
}
// How the action that redeye_menu_event gave last ended: 0 done, 1 failed, 3 canceled.
void redeye_handoff_done(int32_t code) { answer(&g_asked, code == 0 ? 1 : code == 3 && !g_signal ? 3 : 4); }

void rl_thumb_scroll(int start) {
    int was = thumbs_away();
    g_away_scroll += start ? 1 : -1;
    thumbs_apply(was);
}
static int scrolling(void) {
    for (int i = 0; i < 4; i++) if (g_scrolls[i].fd >= 0) return 1;
    return 0;
}
static void scroll_over(Scroll *s) {
    int st_ = 0, code = 1;
    if (waitpid(s->pid, &st_, WNOHANG) == s->pid && WIFEXITED(st_)) code = WEXITSTATUS(st_);
    close(s->fd); s->fd = -1;
    rl_thumb_scroll(0);
    answer(&s->asked, code == 0 ? 1 : code == 3 ? 3 : 4);
}
void rl_thumb_scroll_until(int pidfd, int pid) {
    for (int i = 0; i < 4; i++) if (pidfd >= 0 && g_scrolls[i].fd < 0) {
        g_scrolls[i] = (Scroll){ pidfd, pid, g_asked };
        g_asked = NULL;
        return;
    }
    if (pidfd >= 0) close(pidfd);
    rl_thumb_scroll(0);
}

// Another redeye process is about to take a picture and asks for the previews to be out of it. Wayland has
// no way to leave a window out, and they may show what that picture is not to show. Each process holds
// them on its own; a hold ends with the connection it came over (so also when the process is killed), or
// when it was not renewed for a while (the process hangs).
#define HOLD_MS 10000
static struct { char who[64]; sd_bus_track *track; uint64_t until; } g_hold[16];
static void hold_end(int i) {
    int was = thumbs_away();
    sd_bus_track_unref(g_hold[i].track);
    memmove(g_hold + i, g_hold + i + 1, sizeof g_hold[0] * (size_t)(--g_nhold - i));
    thumbs_apply(was);
}
static int hold_gone(sd_bus_track *track, void *ud) {
    (void)ud;
    for (int i = 0; i < g_nhold; i++) if (g_hold[i].track == track) { hold_end(i); break; }
    return 0;
}
// Ends the holds whose time is up. Milliseconds until the next one, -1 when there is none.
static int holds_sweep(void) {
    int next = -1;
    uint64_t now = now_ms();
    for (int i = g_nhold - 1; i >= 0; i--) {
        if (now >= g_hold[i].until) { hold_end(i); continue; }
        int left = (int)(g_hold[i].until - now) + 5;
        if (next < 0 || left < next) next = left;
    }
    return next;
}
static int app_hide(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    const char *who = sd_bus_message_get_sender(m);
    int i = 0, ok = 0;
    while (who && i < g_nhold && strcmp(g_hold[i].who, who) != 0) i++;
    if (who && i == g_nhold && i < 16) {
        sd_bus_track *track = NULL;
        if (sd_bus_track_new(g_bus, &track, hold_gone, NULL) >= 0 && sd_bus_track_add_name(track, who) >= 0) {
            int was = thumbs_away();
            snprintf(g_hold[i].who, sizeof g_hold[i].who, "%s", who);
            g_hold[i].track = track;
            g_hold[i].until = now_ms() + HOLD_MS;
            g_nhold++;
            thumbs_apply(was);
            ok = 1;
        } else sd_bus_track_unref(track);
    } else if (who && i < g_nhold) { g_hold[i].until = now_ms() + HOLD_MS; ok = 1; }
    // What was sent before this is what the next picture shows.
    if (ok && g_nth && wl_display_roundtrip(rl_dpy) < 0) ok = 0;
    return sd_bus_reply_method_return(m, "b", ok);
}

// The other end, in the process that takes the picture. The hold is good for less than HOLD_MS after it
// was asked for, and asked for again well before that.
static sd_bus *g_keep;
static int g_keeps, g_kept;
static uint64_t g_keep_at;
static int old_app_preview(void) {   // every preview has its file here
    const char *rt = getenv("XDG_RUNTIME_DIR");
    char dir[1024];
    snprintf(dir, sizeof dir, "%s/redeye", (rt && *rt) ? rt : "/tmp");
    DIR *d = opendir(dir);
    int there = 0;
    for (struct dirent *e; d && (e = readdir(d));) there |= !strncmp(e->d_name, "Shot ", 5);
    if (d) closedir(d);
    return there;
}
static int keep_ask(void) {
    if (!g_keep && sd_bus_open_user(&g_keep) < 0) {
        // The address in the environment is wrong, or there is no bus: then where it usually is. An app that
        // cannot be reached at all may still have previews up.
        char usual[64];
        snprintf(usual, sizeof usual, "unix:path=/run/user/%u/bus", (unsigned)getuid());
        g_keep = NULL;
        if (sd_bus_new(&g_keep) < 0 || sd_bus_set_address(g_keep, usual) < 0 || sd_bus_set_bus_client(g_keep, 1) < 0 || sd_bus_start(g_keep) < 0) {
            g_keep = sd_bus_unref(g_keep);
            return !old_app_preview();
        }
    }
    sd_bus_message *m = NULL, *reply = NULL;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    int ok = 0;
    if (sd_bus_message_new_method_call(g_keep, &m, BUS_NAME, BUS_PATH, BUS_NAME, "Hide") >= 0) {
        sd_bus_message_set_auto_start(m, 0);
        if (sd_bus_call(g_keep, m, 1000000, &err, &reply) >= 0) sd_bus_message_read(reply, "b", &ok);
        // An agent may have named a bus of its own, where no app runs.
        else if (rl_agent_run() && old_app_preview()) ok = 0;
        else if (sd_bus_error_has_name(&err, SD_BUS_ERROR_SERVICE_UNKNOWN) || sd_bus_error_has_name(&err, SD_BUS_ERROR_NAME_HAS_NO_OWNER)) ok = 1;   // no app runs
        else if (sd_bus_error_has_name(&err, SD_BUS_ERROR_UNKNOWN_METHOD)) ok = !old_app_preview();
        // An app that does not answer is no trouble when it shows none.
        if (!ok) ok = !old_app_preview();
        if (!ok && rl_debug()) fprintf(stderr, "redeye: the previews could not be hidden: %s\n", err.name ? err.name : "refused");
    }
    sd_bus_error_free(&err);
    sd_bus_message_unref(reply);
    sd_bus_message_unref(m);
    return ok;
}
// Asks the app to take its previews off the screen. Calls nest. 1 when none can be in a picture taken now,
// 2 when that is so, but they were back in the meantime (a picture made earlier may have them).
int rl_previews_hide(void) {
    if (g_bus) return 1;   // this is the app: it has done so itself
    uint64_t now = now_ms();
    if (g_keeps++ && now - g_keep_at < 2000) return g_kept;
    int lapsed = g_keeps > 1 && now - g_keep_at >= HOLD_MS;
    g_keep_at = now;       // before asking: the app counts from later
    g_kept = keep_ask();
    return g_kept && lapsed ? 2 : g_kept;
}
// They may come back. 1 when they were away all the time.
int rl_previews_back(void) {
    if (g_bus) return 1;
    int all = g_kept && now_ms() - g_keep_at < HOLD_MS;
    if (--g_keeps == 0 && g_keep) g_keep = sd_bus_flush_close_unref(g_keep);
    return all;
}

// The private folder for temporary copies. What an app that was killed left there goes first.
static const char *thumb_dir(void) {
    static char dir[1024];
    if (dir[0]) return dir;
    const char *rt = getenv("XDG_RUNTIME_DIR");
    snprintf(dir, sizeof dir, "%s/redeye", (rt && *rt) ? rt : "/tmp");
    mkdir(dir, 0700);
    atexit(thumb_forget);
    DIR *d = g_bus ? opendir(dir) : NULL;   // only the one running app may clean up
    for (struct dirent *e; d && (e = readdir(d));) {
        size_t n = strlen(e->d_name);
        if (strncmp(e->d_name, "Shot ", 5) != 0 || n <= 4 || strcmp(e->d_name + n - 4, ".png") != 0) continue;
        // Closed just before an update: a drop target may still be reading it.
        struct stat was;
        char path[1300];
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        if (fstatat(dirfd(d), e->d_name, &was, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(was.st_mode) && llabs((long long)time(NULL) - was.st_mtime) * 1000 < OLD_MS) old_add(path);
        else unlinkat(dirfd(d), e->d_name, 0);
    }
    if (d) closedir(d);
    return dir;
}
static void thumb_keep_file(Thumb *t) {
    const char *dir = thumb_dir();
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    int fd = -1;
    for (int k = 1; fd < 0 && k < 100; k++) {
        char again[16] = "";
        if (k > 1) snprintf(again, sizeof again, " (%d)", k);
        snprintf(t->file, sizeof t->file, "%s/Shot %04d-%02d-%02d at %02d.%02d.%02d%s.png", dir, tm.tm_year + 1900, tm.tm_mon + 1,
                 tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, again);
        fd = open(t->file, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd < 0 && errno != EEXIST) break;
    }
    if (fd < 0) { t->file[0] = 0; return; }
    int short_of = write_all(fd, t->png, t->png_len);
    close(fd);
    if (short_of) { unlink(t->file); t->file[0] = 0; }   // no room: nothing to drag out
}

// Shows a preview for a new shot, above the earlier ones. `file` is where it was already written, if it
// was: the first button then shows it in its folder instead of saving again.
void redeye_thumb_show(const uint8_t *png, size_t len, const uint8_t *file, size_t file_len) {
    int hidden = g_hidden() || rl_ensure() || !rl_nout || !(rl_layer_shell || rl_wm_base);
    Thumb *t = thumb_new(png, len);
    if (!t) return;
    t->saved = file_len ? strndup((const char *)file, file_len) : NULL;
    t->w = TH_LEAST;
    if (t->saved) thumb_icon(t, 0, 12, ICON_FOLDER, T("Show in Folder"), LOCAL_THUMB_REVEAL, 1);
    else thumb_icon(t, 0, 12, ICON_SAVE, T("Save"), ACT_THUMB_SAVE, 1);
    thumb_icon(t, 1, 12 + TH_ICON + 8, ICON_PENCIL, T("Mark Up"), ACT_MARKUP, 0);
    thumb_icon(t, 2, t->w - 12 - TH_ICON, ICON_CROSS, T("Close the preview. The shot stays on the clipboard."), LOCAL_THUMB_CLOSE, 0);

    // For the docs (onboarding-shots) only: in the app this would write out every shot the person takes.
    const char *shot = g_bus ? NULL : getenv("REDEYE_THUMB_SNAPSHOT");
    if (shot) thumb_write_snapshot(t, shot);
    Thumb **more = hidden ? NULL : realloc(g_th, sizeof *g_th * (size_t)(g_nth + 1));
    if (!more) { thumb_free(t); return; }
    g_th = more;
    static uint32_t number;
    t->number = ++number ? number : ++number;
    thumb_keep_file(t);
    thumbs_measure();
    if (!g_nth) g_looked = outputs_look();
    g_th[g_nth++] = t;
    thumbs_lay_out();
    thumb_map(t);
}

// The request card as its own surface above the preview, for a request that had no picker.
static struct { struct wl_surface *surf; struct zwlr_layer_surface_v1 *layer; RlPlain plain; int w, h; } card;
#define CARD_FOOTER T("Nothing is shared until you choose below.")
static void card_paint(cairo_t *cr) {
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    rl_request_card(cr, 0, 0, 1, CARD_FOOTER);
}
static void card_draw(void) {
    int scale = draw_scale(g_ask ? thumb_place(g_ask) : -1);
    cairo_surface_t *cs = NULL;
    Buf *b = buf_new(card.w * scale, card.h * scale, &cs);
    if (!b) return;
    cairo_t *cr = cairo_create(cs);
    cairo_scale(cr, scale, scale);
    card_paint(cr);
    cairo_destroy(cr);
    cairo_surface_flush(cs);
    cairo_surface_destroy(cs);
    wl_surface_set_buffer_scale(card.surf, scale);
    wl_surface_attach(card.surf, b->b, 0, 0);
    wl_surface_damage_buffer(card.surf, 0, 0, card.w * scale, card.h * scale);
    wl_surface_commit(card.surf);
}
static void card_configure(void *d, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h) {
    (void)d; (void)w; (void)h;
    zwlr_layer_surface_v1_ack_configure(l, serial);
    card_draw();
}
static void card_sized(RlPlain *p, int w, int h) { (void)p; (void)w; (void)h; card_draw(); }
static void card_close(void) {
    if (card.layer) rl_vanish(card.surf, NULL);
    if (card.layer) { zwlr_layer_surface_v1_destroy(card.layer); card.layer = NULL; }
    rl_plain_close(&card.plain);
    if (card.surf) { wl_surface_destroy(card.surf); card.surf = NULL; }
}
static void card_closed(void *d, struct zwlr_layer_surface_v1 *l) { (void)d; (void)l; card_close(); }
// Without the card nobody knows what they agree to.
static void card_gone(RlPlain *p) { (void)p; card_close(); if (g_answer == -1) g_answer = 0; }
static const struct zwlr_layer_surface_v1_listener card_listener = { card_configure, card_closed };
static void card_size(void) {
    cairo_surface_t *probe = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    cairo_t *pc = cairo_create(probe);
    card.w = RL_CARD_W + 1;
    card.h = (int)ceil(rl_request_card(pc, 0, 0, 0, CARD_FOOTER)) + 1;
    cairo_destroy(pc); cairo_surface_destroy(probe);
}

// The last step of an agent request: the shot in the corner with two choices and nothing else
// (no dragging out, no other buttons). Blocks until the person chooses. 1 = share with the
// agent, 0 = cancel, -1 = it could not be shown, or went away unanswered. Runs in the command's own process, not in the tray app.
static int32_t ask(Thumb *t, int32_t demo);
int32_t redeye_thumb_confirm(const uint8_t *png, size_t len, int32_t demo) {
    rl_ensure();
    Thumb *t = thumb_new(png, len);
    if (!t) return -1;
    g_ask = t; g_answer = -1;
    int32_t answer = ask(t, demo);
    g_ask = NULL;
    thumb_free(t);
    return answer;
}
static int32_t ask(Thumb *t, int32_t demo) {
    double sw = button_width(T("Share with Agent")) - 8, cw = button_width(T("Cancel")) - 8;
    t->w = (int)fmax(TH_LEAST, ceil(12 + sw + 16 + cw + 12));
    t->mx = t->my = TH_EDGE;
    thumb_button(t, 0, 12, sw, T("Share with Agent"), LOCAL_CONFIRM_SHARE, 1);
    thumb_button(t, 1, t->w - 12 - cw, cw, T("Cancel"), LOCAL_CONFIRM_CANCEL, 0);
    t->ctl[2].hidden = 1;
    // No picker came first (a window was asked for by name): the request card goes above the
    // preview, so who is asking and why is on screen with the two choices.
    int with_card = rl_request_active() && !rl_request_seen();
    if (with_card) card_size();

    const char *shot = demo ? getenv("REDEYE_THUMB_SNAPSHOT") : NULL;
    if (shot) {
        thumb_write_snapshot(t, shot);
        if (with_card) {
            char path[4200];
            snprintf(path, sizeof path, "%s.card.png", shot);
            cairo_surface_t *cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, card.w * 2, card.h * 2);
            cairo_t *cr = cairo_create(cs);
            cairo_scale(cr, 2, 2);
            card_paint(cr);
            cairo_destroy(cr);
            cairo_surface_write_to_png(cs, path);
            cairo_surface_destroy(cs);
        }
    }
    // Nobody can answer what is not shown, and it is not the person who says no then.
    if (g_hidden() || rl_ensure() || !rl_nout || !(rl_layer_shell || rl_wm_base)) return -1;
    thumbs_measure();
    // Without layer-shell the card could end up anywhere, behind the preview too, unless the extension
    // places it. GNOME without the extension lists no windows to ask for by name: there the picker always
    // comes first.
    int on = thumb_place(t) < 0 ? 0 : thumb_place(t);
    if (with_card && !rl_layer_shell &&
        !(g_placed && rl_shell_place("Redeye request", on, g_room[on].x + TH_EDGE, g_room[on].y + g_room[on].h - TH_EDGE - TH_H - TH_GAP - card.h))) return -1;

    thumb_map(t);
    if (with_card) {
        card.surf = wl_compositor_create_surface(rl_comp);
        if (rl_layer_shell) {
            card.layer = zwlr_layer_shell_v1_get_layer_surface(rl_layer_shell, card.surf, rl_out[on].out, corner_layer(), "redeye-request");
            zwlr_layer_surface_v1_add_listener(card.layer, &card_listener, NULL);
            zwlr_layer_surface_v1_set_size(card.layer, (uint32_t)card.w, (uint32_t)card.h);
            zwlr_layer_surface_v1_set_anchor(card.layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
            zwlr_layer_surface_v1_set_margin(card.layer, 0, 0, TH_EDGE + TH_H + TH_GAP, TH_EDGE);
            zwlr_layer_surface_v1_set_keyboard_interactivity(card.layer, 0);
        }
        // The card is only to be read: clicks go through it.
        struct wl_region *none = wl_compositor_create_region(rl_comp);
        wl_surface_set_input_region(card.surf, none);
        wl_region_destroy(none);
        if (rl_layer_shell) wl_surface_commit(card.surf);
        else rl_plain_open(&card.plain, card.surf, "Redeye request", card.w, card.h, NULL, 1, card_sized, card_gone);
    }
    wl_display_flush(rl_dpy);
    while (g_answer == -1) {
        if (ui_wait(-1) < 0) { g_answer = -2; break; }
    }
    int answer = g_answer < 0 ? -1 : g_answer;
    card_close();
    t->open = 0;
    thumb_unmap(t);
    if (rl_dpy) wl_display_roundtrip(rl_dpy);
    return answer;
}

// The preview the last action came from: writes its shot to `path`. 0 on success.
int32_t redeye_thumb_save(const uint8_t *path, size_t len) {
    Thumb *t = thumb_by(g_acted);
    if (!t || len == 0 || len >= 4096) return 1;
    char p[4096];
    memcpy(p, path, len); p[len] = 0;
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return 1;
    int bad = write_all(fd, t->png, t->png_len);
    if (close(fd) != 0) bad = 1;
    if (bad) unlink(p);   // a full disk: no half picture
    return bad;
}
void redeye_thumb_close(void) {
    Thumb *t = thumb_by(g_acted);
    if (t) thumb_drop(t);
}
const uint8_t *rl_thumb_png(size_t *len) {
    Thumb *t = thumb_by(g_acted);
    *len = t ? t->png_len : 0;
    return t ? t->png : NULL;
}

// The folder of a file, on its own.
static void open_folder_of(const char *path) {
    const char *end = strrchr(path, '/');
    if (end) redeye_open_folder((const uint8_t *)path, end == path ? 1 : (size_t)(end - path));
}
static int on_shown(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    char *path = ud;
    if (sd_bus_message_is_method_error(m, NULL)) open_folder_of(path);
    free(path);
    return 0;
}
// The folder of a saved shot with the shot selected, where a file manager does that. Else, and when the
// file has been moved or deleted since, just the folder. Nothing here waits for the file manager.
#define SHOW_US 10000000   // it may have to start first
static void show_in_folder(const char *path) {
    size_t cap = strlen(path) * 3 + 16;
    char *uri = malloc(cap), *keep = strdup(path);
    sd_bus_message *m = NULL;
    int sent = 0;
    if (uri && keep && g_bus && access(path, F_OK) == 0) {
        uri_for(path, uri, cap);
        sent = sd_bus_message_new_method_call(g_bus, &m, "org.freedesktop.FileManager1", "/org/freedesktop/FileManager1",
                                              "org.freedesktop.FileManager1", "ShowItems") >= 0 &&
               sd_bus_message_append(m, "ass", 1, uri, "") >= 0 &&
               sd_bus_call_async(g_bus, NULL, m, on_shown, keep, SHOW_US) >= 0;
        sd_bus_message_unref(m);
        if (sent) sd_bus_flush(g_bus);
    }
    free(uri);
    if (!sent) { open_folder_of(path); free(keep); }
}

// A button of a preview. What the core does goes in the queue with the preview's number, so that
// clicks on two previews are each about their own.
static void thumb_act(Thumb *t, uint32_t action) {
    if (action == LOCAL_CONFIRM_SHARE) g_answer = 1;
    else if (action == LOCAL_CONFIRM_CANCEL) g_answer = 0;
    else if (action == LOCAL_THUMB_CLOSE) thumb_drop(t);
    else if (action == LOCAL_THUMB_REVEAL) { if (t->saved) show_in_folder(t->saved); thumb_drop(t); }
    else { post(action, t->number); thumb_draw(t); }
}

static void local_action(uint32_t action) {
    if (action == LOCAL_KEYS) rl_keys_change();
    else if (action == LOCAL_COPY_BIND) {
        if (rl_copy("text/plain;charset=utf-8", (const uint8_t *)st.line, strlen(st.line)) == 0) st.copied_at = now_ms();
        settings_refresh();
    } else if (action == LOCAL_EXTENSION) {
        if (!rl_ext_set(st.ext < RL_EXT_STOPPED, g_version)) rl_tell("The GNOME extension could not be installed");
        settings_refresh();
    }
}

// ---------------------------------------------------------------------------------------------
// Shared with the canvas and the scrolling capture bar

struct wl_buffer *rl_buffer(int w, int h, cairo_surface_t **cs) { Buf *b = buf_new(w, h, cs); return b ? b->b : NULL; }
double rl_text(cairo_t *cr, const char *s, double x, double y, double size, int strong, uint32_t color) {
    return text(cr, s, x, y, SANS, size, strong ? PANGO_WEIGHT_MEDIUM : PANGO_WEIGHT_NORMAL, color, 0, 0, 0, NULL);
}
double rl_text_width(const char *s, double size, int strong) { return text_width(s, SANS, size, strong ? PANGO_WEIGHT_MEDIUM : PANGO_WEIGHT_NORMAL); }
double rl_button_width(const char *label) { return button_width(label) - 8; }
void rl_button(cairo_t *cr, const char *label, double x, double y, double w, double h, int main, int hover, int down) {
    Ctl c = { CTL_BUTTON, x, y, w, h, "", 0, 0, main, 0 };
    snprintf(c.label, sizeof c.label, "%s", label);
    draw_ctl(cr, &c, hover, down, 0);
}
void rl_panel(cairo_t *cr, double w, double h) {
    rounded(cr, 0.5, 0.5, w - 1, h - 1, 10);
    rgb(cr, C_BG); cairo_fill_preserve(cr);
    rgb(cr, C_EDGE); cairo_set_line_width(cr, 1); cairo_stroke(cr);
}
void rl_language(PangoLayout *lay) { lay_language(lay); }
void rl_uri(const char *path, char *out, size_t cap) { uri_for(path, out, cap); }

// ---------------------------------------------------------------------------------------------
// The tray item: org.kde.StatusNotifierItem with a com.canonical.dbusmenu menu

static int g_icon_wanted = 1;
static const struct { int id; const char *label; uint32_t action; int enabled; } MENU[] = {
    { 1, "Capture Area or Window", ACT_AREA, 1 },
    { 2, "Capture Whole Screen", ACT_SCREEN, 1 },
    { 10, "Scrolling Capture", ACT_SCROLL, 1 },
    { 11, "Screenshot History", ACT_HISTORY, 1 },
    { 3, NULL, 0, 1 },
    { 4, "Open Folder", ACT_OPEN, 1 },
    { 5, "Settings…", ACT_SETTINGS, 1 },
    { 6, NULL, 0, 1 },
    { 7, "", 0, 0 },          // "Redeye <version>"
    { 9, "Check for Updates…", ACT_UPDATE_NOW, 1 },
    { 8, "Quit Redeye", ACT_QUIT, 1 },
};
#define MENU_N ((int)(sizeof MENU / sizeof MENU[0]))
// Scrolling capture has to place its panel beside the area, which GNOME lets no app do without the extension.
static int menu_enabled(int i) { return MENU[i].enabled && (MENU[i].action != ACT_SCROLL || rl_layer_shell || rl_shell_here() == 1); }
static const char *menu_label(int i) {
    static char about[48];
    if (MENU[i].id == 7) { snprintf(about, sizeof about, "Redeye %s", g_version); return about; }
    return MENU[i].label ? T(MENU[i].label) : NULL;
}

// The mark as ARGB32 pixels in network byte order, which is what tray hosts expect.
static int append_pixmaps(sd_bus_message *m) {
    static const int sizes[] = { 22, 32, 48, 64 };
    int r = sd_bus_message_open_container(m, 'a', "(iiay)");
    if (r < 0) return r;
    for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        int n = sizes[i];
        cairo_surface_t *cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, n, n);
        cairo_t *cr = cairo_create(cs);
        draw_mark(cr, 0, 0, n, C_TEXT);
        cairo_destroy(cr);
        cairo_surface_flush(cs);
        const uint8_t *src = cairo_image_surface_get_data(cs);
        int stride = cairo_image_surface_get_stride(cs);
        uint8_t *out = malloc((size_t)n * n * 4);
        for (int y = 0; y < n; y++) for (int x = 0; x < n; x++) {
            uint32_t v;
            memcpy(&v, src + y * stride + x * 4, 4);
            uint8_t a = (uint8_t)(v >> 24), rr = (uint8_t)(v >> 16), gg = (uint8_t)(v >> 8), bb = (uint8_t)v;
            if (a) { rr = (uint8_t)(rr * 255 / a); gg = (uint8_t)(gg * 255 / a); bb = (uint8_t)(bb * 255 / a); }
            uint8_t *o = out + ((size_t)y * n + x) * 4;
            o[0] = a; o[1] = rr; o[2] = gg; o[3] = bb;
        }
        cairo_surface_destroy(cs);
        r = sd_bus_message_open_container(m, 'r', "iiay");
        if (r >= 0) r = sd_bus_message_append(m, "ii", n, n);
        if (r >= 0) r = sd_bus_message_append_array(m, 'y', out, (size_t)n * n * 4);
        if (r >= 0) r = sd_bus_message_close_container(m);
        free(out);
        if (r < 0) return r;
    }
    return sd_bus_message_close_container(m);
}
static int sni_get(sd_bus *bus, const char *path, const char *iface, const char *prop, sd_bus_message *reply, void *ud, sd_bus_error *err) {
    (void)bus; (void)path; (void)iface; (void)ud; (void)err;
    if (!strcmp(prop, "Category")) return sd_bus_message_append(reply, "s", "ApplicationStatus");
    if (!strcmp(prop, "Id")) return sd_bus_message_append(reply, "s", "redeye");
    if (!strcmp(prop, "Title")) return sd_bus_message_append(reply, "s", "Redeye");
    if (!strcmp(prop, "Status")) return sd_bus_message_append(reply, "s", "Active");
    if (!strcmp(prop, "WindowId")) return sd_bus_message_append(reply, "i", 0);
    if (!strcmp(prop, "IconName") || !strcmp(prop, "OverlayIconName") || !strcmp(prop, "AttentionIconName") ||
        !strcmp(prop, "AttentionMovieName") || !strcmp(prop, "IconThemePath")) return sd_bus_message_append(reply, "s", "");
    if (!strcmp(prop, "IconPixmap")) return append_pixmaps(reply);
    if (!strcmp(prop, "OverlayIconPixmap") || !strcmp(prop, "AttentionIconPixmap")) {
        int r = sd_bus_message_open_container(reply, 'a', "(iiay)");
        return r < 0 ? r : sd_bus_message_close_container(reply);
    }
    if (!strcmp(prop, "ToolTip")) {
        int r = sd_bus_message_open_container(reply, 'r', "sa(iiay)ss");
        if (r >= 0) r = sd_bus_message_append(reply, "s", "");
        if (r >= 0) r = sd_bus_message_open_container(reply, 'a', "(iiay)");
        if (r >= 0) r = sd_bus_message_close_container(reply);
        if (r >= 0) r = sd_bus_message_append(reply, "ss", "Redeye", T("Screenshots, without accounts"));
        return r < 0 ? r : sd_bus_message_close_container(reply);
    }
    if (!strcmp(prop, "ItemIsMenu")) return sd_bus_message_append(reply, "b", 1);
    if (!strcmp(prop, "Menu")) return sd_bus_message_append(reply, "o", "/MenuBar");
    return -ENOENT;
}
// A plain click on hosts that do not open the menu themselves shows Settings; a middle click
// starts a capture.
static int sni_activate(sd_bus_message *m, void *ud, sd_bus_error *err) { (void)ud; (void)err; redeye_post_action(ACT_SETTINGS, 0); return sd_bus_reply_method_return(m, ""); }
static int sni_secondary(sd_bus_message *m, void *ud, sd_bus_error *err) { (void)ud; (void)err; redeye_post_action(ACT_AREA, 0); return sd_bus_reply_method_return(m, ""); }
static int sni_nothing(sd_bus_message *m, void *ud, sd_bus_error *err) { (void)ud; (void)err; return sd_bus_reply_method_return(m, ""); }
static const sd_bus_vtable sni_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_PROPERTY("Category", "s", sni_get, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Id", "s", sni_get, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Title", "s", sni_get, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Status", "s", sni_get, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("WindowId", "i", sni_get, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("IconName", "s", sni_get, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("IconThemePath", "s", sni_get, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("IconPixmap", "a(iiay)", sni_get, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("OverlayIconName", "s", sni_get, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("OverlayIconPixmap", "a(iiay)", sni_get, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("AttentionIconName", "s", sni_get, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("AttentionIconPixmap", "a(iiay)", sni_get, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("AttentionMovieName", "s", sni_get, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("ToolTip", "(sa(iiay)ss)", sni_get, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("ItemIsMenu", "b", sni_get, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Menu", "o", sni_get, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_METHOD("Activate", "ii", "", sni_activate, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SecondaryActivate", "ii", "", sni_secondary, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("ContextMenu", "ii", "", sni_nothing, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Scroll", "is", "", sni_nothing, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("NewTitle", "", 0),
    SD_BUS_SIGNAL("NewIcon", "", 0),
    SD_BUS_SIGNAL("NewStatus", "s", 0),
    SD_BUS_VTABLE_END,
};

static int menu_index(int id) { for (int i = 0; i < MENU_N; i++) if (MENU[i].id == id) return i; return -1; }
static int append_item_props(sd_bus_message *m, int i) {
    int r = sd_bus_message_open_container(m, 'a', "{sv}");
    if (r < 0) return r;
    if (i < 0) r = sd_bus_message_append(m, "{sv}", "children-display", "s", "submenu");
    else if (!MENU[i].label && MENU[i].id != 7) r = sd_bus_message_append(m, "{sv}", "type", "s", "separator");
    else r = sd_bus_message_append(m, "{sv}{sv}", "label", "s", menu_label(i), "enabled", "b", menu_enabled(i));
    return r < 0 ? r : sd_bus_message_close_container(m);
}
static int append_item(sd_bus_message *m, int i, int with_children) {
    int r = sd_bus_message_open_container(m, 'r', "ia{sv}av");
    if (r >= 0) r = sd_bus_message_append(m, "i", i < 0 ? 0 : MENU[i].id);
    if (r >= 0) r = append_item_props(m, i);
    if (r >= 0) r = sd_bus_message_open_container(m, 'a', "v");
    if (r >= 0 && i < 0 && with_children) {
        for (int k = 0; k < MENU_N && r >= 0; k++) {
            r = sd_bus_message_open_container(m, 'v', "(ia{sv}av)");
            if (r >= 0) r = append_item(m, k, 0);
            if (r >= 0) r = sd_bus_message_close_container(m);
        }
    }
    if (r >= 0) r = sd_bus_message_close_container(m);
    return r < 0 ? r : sd_bus_message_close_container(m);
}
static int menu_get_layout(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    int parent = 0, depth = 0;
    if (sd_bus_message_read(m, "ii", &parent, &depth) < 0) return -EINVAL;
    sd_bus_message *reply = NULL;
    int r = sd_bus_message_new_method_return(m, &reply);
    if (r >= 0) r = sd_bus_message_append(reply, "u", 1u);
    if (r >= 0) r = append_item(reply, parent == 0 ? -1 : menu_index(parent), depth != 0);
    if (r >= 0) r = sd_bus_send(NULL, reply, NULL);
    sd_bus_message_unref(reply);
    return r;
}
static int menu_get_group(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    int ids[32], n = 0;
    if (sd_bus_message_enter_container(m, 'a', "i") < 0) return -EINVAL;
    int id;
    while (sd_bus_message_read(m, "i", &id) > 0) if (n < 32) ids[n++] = id;
    sd_bus_message_exit_container(m);
    sd_bus_message *reply = NULL;
    int r = sd_bus_message_new_method_return(m, &reply);
    if (r >= 0) r = sd_bus_message_open_container(reply, 'a', "(ia{sv})");
    for (int k = 0; r >= 0 && k < (n ? n : MENU_N + 1); k++) {
        int want = n ? ids[k] : (k == 0 ? 0 : MENU[k - 1].id);
        int i = want == 0 ? -1 : menu_index(want);
        if (want != 0 && i < 0) continue;
        r = sd_bus_message_open_container(reply, 'r', "ia{sv}");
        if (r >= 0) r = sd_bus_message_append(reply, "i", want);
        if (r >= 0) r = append_item_props(reply, i);
        if (r >= 0) r = sd_bus_message_close_container(reply);
    }
    if (r >= 0) r = sd_bus_message_close_container(reply);
    if (r >= 0) r = sd_bus_send(NULL, reply, NULL);
    sd_bus_message_unref(reply);
    return r;
}
static int menu_get_property(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    int id; const char *name;
    if (sd_bus_message_read(m, "is", &id, &name) < 0) return -EINVAL;
    int i = menu_index(id);
    if (i >= 0 && !strcmp(name, "label")) return sd_bus_reply_method_return(m, "v", "s", menu_label(i) ? menu_label(i) : "");
    if (i >= 0 && !strcmp(name, "enabled")) return sd_bus_reply_method_return(m, "v", "b", menu_enabled(i));
    return sd_bus_reply_method_return(m, "v", "s", "");
}
static pid_t bus_pid(const char *name) {
    sd_bus_creds *c = NULL;
    pid_t pid = 0;
    if (name && sd_bus_get_name_creds(g_bus, name, SD_BUS_CREDS_PID, &c) >= 0) sd_bus_creds_get_pid(c, &pid);
    sd_bus_creds_unref(c);
    return pid;
}
// Whether a click comes from what shows the tray: the program that is the tray's watcher or a host of it.
static int from_tray(sd_bus_message *m) {
    pid_t who = bus_pid(sd_bus_message_get_sender(m));
    char **names = NULL;
    int ok = 0;
    if (who > 0 && sd_bus_list_names(g_bus, &names, NULL) >= 0)
        for (char **n = names; n && *n; n++) {
            if (!ok && (strstr(*n, "StatusNotifierWatcher") || strstr(*n, "StatusNotifierHost"))) ok = bus_pid(*n) == who;
            free(*n);
        }
    free(names);
    return ok;
}
static void menu_clicked(sd_bus_message *m, int id, const char *event) {
    int i = menu_index(id);
    if (i < 0 || !MENU[i].action || strcmp(event, "clicked") != 0) return;
    // The whole screen is taken without another word. Anybody can send this, so for others than the tray
    // the person is asked what to take.
    redeye_post_action(MENU[i].action == ACT_SCREEN && !from_tray(m) ? (uint32_t)ACT_AREA : MENU[i].action, 0);
}
static int menu_event(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    int id; const char *event;
    if (sd_bus_message_read(m, "is", &id, &event) < 0) return -EINVAL;
    menu_clicked(m, id, event);
    return sd_bus_reply_method_return(m, "");
}
static int menu_event_group(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    if (sd_bus_message_enter_container(m, 'a', "(isvu)") < 0) return -EINVAL;
    while (sd_bus_message_enter_container(m, 'r', "isvu") > 0) {
        int id; const char *event;
        if (sd_bus_message_read(m, "is", &id, &event) > 0) menu_clicked(m, id, event);
        sd_bus_message_skip(m, "vu");
        sd_bus_message_exit_container(m);
    }
    sd_bus_message_exit_container(m);
    sd_bus_message *reply = NULL;
    int r = sd_bus_message_new_method_return(m, &reply);
    if (r >= 0) r = sd_bus_message_open_container(reply, 'a', "i");
    if (r >= 0) r = sd_bus_message_close_container(reply);
    if (r >= 0) r = sd_bus_send(NULL, reply, NULL);
    sd_bus_message_unref(reply);
    return r;
}
static int menu_about(sd_bus_message *m, void *ud, sd_bus_error *err) { (void)ud; (void)err; return sd_bus_reply_method_return(m, "b", 0); }
static int menu_about_group(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    sd_bus_message *reply = NULL;
    int r = sd_bus_message_new_method_return(m, &reply);
    for (int k = 0; k < 2 && r >= 0; k++) {
        r = sd_bus_message_open_container(reply, 'a', "i");
        if (r >= 0) r = sd_bus_message_close_container(reply);
    }
    if (r >= 0) r = sd_bus_send(NULL, reply, NULL);
    sd_bus_message_unref(reply);
    return r;
}
static int menu_get(sd_bus *bus, const char *path, const char *iface, const char *prop, sd_bus_message *reply, void *ud, sd_bus_error *err) {
    (void)bus; (void)path; (void)iface; (void)ud; (void)err;
    if (!strcmp(prop, "Version")) return sd_bus_message_append(reply, "u", 3u);
    if (!strcmp(prop, "TextDirection")) return sd_bus_message_append(reply, "s", "ltr");
    if (!strcmp(prop, "Status")) return sd_bus_message_append(reply, "s", "normal");
    if (!strcmp(prop, "IconThemePath")) {
        int r = sd_bus_message_open_container(reply, 'a', "s");
        return r < 0 ? r : sd_bus_message_close_container(reply);
    }
    return -ENOENT;
}
static const sd_bus_vtable menu_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_PROPERTY("Version", "u", menu_get, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("TextDirection", "s", menu_get, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Status", "s", menu_get, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("IconThemePath", "as", menu_get, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_METHOD("GetLayout", "iias", "u(ia{sv}av)", menu_get_layout, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("GetGroupProperties", "aias", "a(ia{sv})", menu_get_group, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("GetProperty", "is", "v", menu_get_property, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Event", "isvu", "", menu_event, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("EventGroup", "a(isvu)", "ai", menu_event_group, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("AboutToShow", "i", "b", menu_about, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("AboutToShowGroup", "ai", "aiai", menu_about_group, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("LayoutUpdated", "ui", 0),
    SD_BUS_SIGNAL("ItemsPropertiesUpdated", "a(ia{sv})a(ias)", 0),
    SD_BUS_VTABLE_END,
};

static void tray_register(void) {
    if (!g_tray) return;
    const char *me = NULL;
    if (sd_bus_get_unique_name(g_tray, &me) < 0 || !me) return;
    // No reply needed: with no tray host running the call simply fails, and the item appears
    // when one starts (see tray_watcher_changed).
    sd_bus_message *m = NULL;
    if (sd_bus_message_new_method_call(g_tray, &m, "org.kde.StatusNotifierWatcher", "/StatusNotifierWatcher",
                                       "org.kde.StatusNotifierWatcher", "RegisterStatusNotifierItem") >= 0) {
        sd_bus_message_set_auto_start(m, 0);
        sd_bus_message_set_expect_reply(m, 0);
        if (sd_bus_message_append(m, "s", me) >= 0) sd_bus_send(g_tray, m, NULL);
    }
    sd_bus_message_unref(m);
    sd_bus_flush(g_tray);
}
static int tray_watcher_changed(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    const char *name, *old, *new_owner;
    if (sd_bus_message_read(m, "sss", &name, &old, &new_owner) >= 0 && new_owner && *new_owner) tray_register();
    return 0;
}
static void tray_stop(void) {
    if (!g_tray) return;
    sd_bus_flush(g_tray);
    sd_bus_close(g_tray);
    sd_bus_unref(g_tray);
    g_tray = NULL;
}
static void tray_start(void) {
    if (g_tray || g_hidden()) return;
    if (sd_bus_open_user(&g_tray) < 0) { g_tray = NULL; return; }
    if (sd_bus_add_object_vtable(g_tray, NULL, "/StatusNotifierItem", "org.kde.StatusNotifierItem", sni_vtable, NULL) < 0 ||
        sd_bus_add_object_vtable(g_tray, NULL, "/MenuBar", "com.canonical.dbusmenu", menu_vtable, NULL) < 0) { tray_stop(); return; }
    sd_bus_match_signal(g_tray, NULL, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameOwnerChanged",
                        tray_watcher_changed, NULL);
    // Narrow the match to the watcher's name so other apps coming and going do not wake us.
    sd_bus_add_match(g_tray, NULL, "type='signal',sender='org.freedesktop.DBus',member='NameOwnerChanged',arg0='org.kde.StatusNotifierWatcher'", tray_watcher_changed, NULL);
    tray_register();
}

// Shows or hides the tray item.
void redeye_menu_icon(int32_t show) {
    g_icon_wanted = show != 0;
    st.icon = g_icon_wanted;
    if (g_icon_wanted) tray_start(); else tray_stop();
    settings_refresh();
}

// ---------------------------------------------------------------------------------------------
// One running instance, reachable from the command line

// Whether a message comes from this very program, as `redeye capture` does.
static int from_redeye(sd_bus_message *m) {
    pid_t who = bus_pid(sd_bus_message_get_sender(m));
    char path[64];
    struct stat a, b;
    snprintf(path, sizeof path, "/proc/%d/exe", (int)who);
    return who > 0 && stat(path, &a) == 0 && stat("/proc/self/exe", &b) == 0 && a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}
// Do answers at once whether the action was taken. DoWait, for the captures, answers when it is over:
// 0 not taken, 1 done, 3 canceled, 4 failed (the app has said why), 5 not taken as another capture is open.
static int app_do(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    int waits = !strcmp(sd_bus_message_get_member(m), "DoWait");
    uint32_t action = 0;
    if (sd_bus_message_read(m, "u", &action) < 0) return -EINVAL;
    int shot = action == ACT_AREA || action == ACT_SCREEN || action == ACT_SCROLL;
    int ok = shot || action == ACT_SETTINGS || action == ACT_REOPEN || action == ACT_SHOW || action == ACT_QUIT;
    // The whole screen is taken without asking: not for just anybody.
    if (action == ACT_SCREEN && !from_redeye(m)) ok = 0;
    // Whoever asked may have waited in vain (Redeye was busy with an update) and done it alone.
    sd_bus_message *reply = NULL;
    int there = 1;
    if (sd_bus_call_method(g_bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameHasOwner", NULL, &reply,
                           "s", sd_bus_message_get_sender(m)) >= 0) sd_bus_message_read(reply, "b", &there);
    sd_bus_message_unref(reply);
    // The shortcut again while a pick is open is no second pick.
    int open = rl_picking();
    if (waits) {
        open = open || scrolling() || g_asked;
        for (int i = g_qhead; i != g_qtail; i = (i + 1) % 64) if (g_queue[i].asked) open = 1;
        int before = g_qtail;
        if (ok && shot && there && !open) redeye_post_action(action, 0);
        if (g_qtail == before) return sd_bus_reply_method_return(m, "i", ok && shot && open ? 5 : 0);
        g_queue[before].asked = sd_bus_message_ref(m);
        return 1;
    }
    if (ok && there && !(shot && open)) redeye_post_action(action, 0);
    return sd_bus_reply_method_return(m, "b", ok);
}
static const sd_bus_vtable app_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Do", "u", "b", app_do, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("DoWait", "u", "i", app_do, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Hide", "", "b", app_hide, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END,
};

// 1 when the app runs in another process.
int32_t redeye_app_running(void) {
    if (getenv("REDEYE_STANDALONE")) return 0;
    sd_bus *bus = NULL;
    if (sd_bus_open_user(&bus) < 0) return 0;
    sd_bus_message *reply = NULL;
    int on = 0;
    if (sd_bus_call_method(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameHasOwner",
                           NULL, &reply, "s", BUS_NAME) >= 0 && sd_bus_message_read(reply, "b", &on) < 0) on = 0;
    sd_bus_message_unref(reply);
    sd_bus_flush_close_unref(bus);
    return on ? 1 : 0;
}

// Asks the running Redeye to do `action` (1 capture area, 2 capture screen, 13 show Settings, 24 scroll,
// 26 show the shot another redeye left for it).
// A capture is waited for, however long the person takes. 0 nobody took it, 1 done (or just taken: a window
// to show, and an app from before 1.0.0), 3 canceled, 4 failed or the app is gone, 5 another capture is open.
int32_t redeye_handoff(uint32_t action) {
    if (getenv("REDEYE_STANDALONE")) return 0;
    sd_bus *bus = NULL;
    if (sd_bus_open_user(&bus) < 0) return 0;
    int how = 0, wait = action == ACT_AREA || action == ACT_SCREEN || action == ACT_SCROLL;
    // Only an app that answers now is waited for without an end: one that hangs would keep the command.
    sd_bus_message *m = NULL;
    if (wait && sd_bus_message_new_method_call(bus, &m, BUS_NAME, BUS_PATH, "org.freedesktop.DBus.Peer", "Ping") >= 0) {
        sd_bus_message_set_auto_start(m, 0);
        if (sd_bus_call(bus, m, 2000000, NULL, NULL) < 0) { sd_bus_message_unref(m); sd_bus_flush_close_unref(bus); return 0; }
    }
    m = sd_bus_message_unref(m);
    for (int again = 1; again;) {
        again = 0;
        sd_bus_message *reply = NULL;
        sd_bus_error err = SD_BUS_ERROR_NULL;
        if (sd_bus_message_new_method_call(bus, &m, BUS_NAME, BUS_PATH, BUS_NAME, wait ? "DoWait" : "Do") >= 0) {
            sd_bus_message_set_auto_start(m, 0);
            if (sd_bus_message_append(m, "u", action) < 0) how = 0;
            else if (sd_bus_call(bus, m, wait ? UINT64_MAX : 2000000, &err, &reply) >= 0) {
                if (sd_bus_message_read(reply, wait ? "i" : "b", &how) < 0) how = 0;
            }
            else if (wait && sd_bus_error_has_name(&err, SD_BUS_ERROR_UNKNOWN_METHOD)) { wait = 0; again = 1; }
            else if (wait && !sd_bus_error_has_name(&err, SD_BUS_ERROR_SERVICE_UNKNOWN) && !sd_bus_error_has_name(&err, SD_BUS_ERROR_NAME_HAS_NO_OWNER)) how = 4;
        }
        sd_bus_error_free(&err);
        sd_bus_message_unref(reply);
        m = sd_bus_message_unref(m);
    }
    sd_bus_flush_close_unref(bus);
    return how;
}

// Starts the tray app. 0 ok, 1 when there is no Wayland session to run in. When Redeye is
// already running this asks it to show Settings and exits: there is one Redeye per session.
int32_t redeye_menu_open(const uint8_t *version, size_t len) {
    snprintf(g_version, sizeof g_version, "%.*s", (int)len, (const char *)version);
    if (rl_ensure() != 0) return 1;
    if (sd_bus_open_user(&g_bus) >= 0) {
        int r = sd_bus_request_name(g_bus, BUS_NAME, 0);
        if (r == -EEXIST || r == -EALREADY) {
            sd_bus_flush_close_unref(g_bus);
            g_bus = NULL;
            exit(redeye_handoff(ACT_REOPEN) == 1 ? 0 : 1);
        }
        sd_bus_add_object_vtable(g_bus, NULL, BUS_PATH, BUS_NAME, app_vtable, NULL);
    } else g_bus = NULL;
    rl_ext_refresh(g_version);
    struct sigaction sa = { .sa_handler = on_signal };
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
    // Started by hand (not by the session at login): the core shows Settings when the tray item
    // is hidden, so there is always a sign that Redeye is running.
    if (!getenv("REDEYE_LOGIN")) redeye_post_action(ACT_LAUNCHED, 1);
    // The first update check: a while after starting (at once when a test names the manifest).
    g_update_at = now_ms() + (getenv("REDEYE_UPDATE_URL") ? 5000 : 90000);
    return 0;
}

// Blocks until a menu item, a window control or another Redeye asks for something.
uint32_t redeye_menu_event(void) {
    redeye_handoff_done(1);   // whoever has not been answered was not served
    rl_keys_quiet(1); bus_drain(rl_keys_bus()); rl_keys_quiet(0);
    for (;;) {
        if (g_signal) { tray_stop(); return ACT_QUIT; }
        if (g_qhead != g_qtail) {
            uint32_t a = g_queue[g_qhead].action, about = g_queue[g_qhead].thumb;
            g_asked = g_queue[g_qhead].asked;
            g_qhead = (g_qhead + 1) % 64;
            if (about && !thumb_by(about)) continue;   // a second click on one that is done
            g_acted = about;
            if (a == ACT_QUIT) tray_stop();
            g_worked = 1;
            return a;
        }
        if (rl_dpy) wl_display_dispatch_pending(rl_dpy);
        bus_drain(&g_bus); bus_drain(&g_tray); bus_drain(rl_keys_bus());
        if (g_qhead != g_qtail) continue;
        thumbs_settle();
        // What a capture used goes back to the system before a long wait.
        if (g_worked) { g_worked = 0; malloc_trim(0); }
        // "Copied" on the bind line's button goes back to "Copy" after a moment.
        int wait = old_sweep(), tip = tips_sweep();
        if (tip >= 0 && (wait < 0 || tip < wait)) wait = tip;
        // The update check: only from here, where nothing else is going on, and not while a
        // preview is waiting to be used (a relaunch would take it away).
        uint64_t now = now_ms();
        int busy = st.win.open || ob.win.open || g_drag.source || scrolling();   // a relaunch would end these too
        if (g_update_at && now >= g_update_at) {
            if (g_nth || busy) g_update_at = now + 60000;
            else { g_update_at = now + 6ull * 3600 * 1000; redeye_post_action(ACT_UPDATE_TICK, 1); continue; }
        }
        if (g_nth) g_clear_at = 0;
        if (g_clear_at && now >= g_clear_at) {
            if (busy) g_clear_at = now + clear_ms();
            else { g_clear_at = 0; redeye_post_action(ACT_CLEAR, 1); continue; }
        }
        if (g_clear_at && (wait < 0 || (int)(g_clear_at - now) + 20 < wait)) wait = (int)(g_clear_at - now) + 20;
        if (g_update_at && (wait < 0 || (int)(g_update_at - now) + 20 < wait)) wait = (int)(g_update_at - now) + 20;
        if (st.copied_at && st.win.open) {
            uint64_t age = now_ms() - st.copied_at;
            if (age >= 4000) { st.copied_at = 0; settings_refresh(); }
            else if (wait < 0 || (int)(4000 - age) + 20 < wait) wait = (int)(4000 - age) + 20;
        }
        if (ui_wait(wait) < 0) { tray_stop(); return ACT_QUIT; }   // the compositor is gone
    }
}

// During a pick the app still answers: the shortcut, the tray, a request to end.
int rl_pick_wait(int ms) {
    if (g_signal) return -1;
    if (ui_wait(ms) < 0) return -1;
    rl_keys_quiet(1); bus_drain(rl_keys_bus()); rl_keys_quiet(0);
    return g_signal ? -1 : 0;
}

// Lets a menu finish closing and our windows settle before a capture, so they are not in it.
void redeye_menu_settle(void) { ui_wait_for(250); }

// A short desktop notification ("640 x 400 px, copied").
static uint32_t g_notify_id;
static int notify_done(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    uint32_t id = 0;
    if (!sd_bus_message_is_method_error(m, NULL) && sd_bus_message_read(m, "u", &id) >= 0) g_notify_id = id;
    return 0;
}
void redeye_menu_flash(const uint8_t *text_, size_t len) {
    if (!g_bus || len == 0) return;
    // The core's message is English: a whole sentence the table knows, or "W x H px" followed
    // by ", copied" and ", saved", which are translated piece by piece.
    char english[256], body[400];
    snprintf(english, sizeof english, "%.*s", (int)len, (const char *)text_);
    rl_whole_utf8(english);
    const char *whole = T(english);
    if (whole != english) snprintf(body, sizeof body, "%s", whole);
    else {
        static const char *tails[] = { ", copied", ", saved" };
        static const char *heads[] = { "Capture failed" };
        static const char could_not[] = "Could not save to ";
        size_t n = 0;
        const char *p = english;
        if (!strncmp(p, could_not, sizeof could_not - 1)) {
            n = (size_t)snprintf(body, sizeof body, T("Could not save to %s"), p + sizeof could_not - 1);
            if (n >= sizeof body) n = sizeof body - 1;
            p += strlen(p);
        }
        if (!strncmp(p, heads[0], strlen(heads[0])) && p[strlen(heads[0])] == ':') {
            n += (size_t)snprintf(body, sizeof body, "%s", T(heads[0]));
            p += strlen(heads[0]);
        }
        while (*p && n + 1 < sizeof body) {
            int did = 0;
            for (int i = 0; i < 2 && !did; i++) {
                size_t tl = strlen(tails[i]);
                if (!strncmp(p, tails[i], tl)) { n += (size_t)snprintf(body + n, sizeof body - n, "%s", T(tails[i])); p += tl; did = 1; }
            }
            if (!did) body[n++] = *p++;
            if (n >= sizeof body) n = sizeof body - 1;
        }
        body[n] = 0;
    }
    rl_whole_utf8(body);   // D-Bus takes no half characters
    sd_bus_message *m = NULL;
    int r = sd_bus_message_new_method_call(g_bus, &m, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
                                           "org.freedesktop.Notifications", "Notify");
    if (r >= 0) r = sd_bus_message_append(m, "susss", "Redeye", g_notify_id, "", "Redeye", body);
    if (r >= 0) r = sd_bus_message_append(m, "as", 0);
    if (r >= 0) r = sd_bus_message_append(m, "a{sv}", 2, "urgency", "y", 0, "transient", "b", 1);
    if (r >= 0) r = sd_bus_message_append(m, "i", 2500);
    if (r >= 0) sd_bus_call_async(g_bus, NULL, m, notify_done, NULL, 2000000);
    sd_bus_message_unref(m);
    sd_bus_flush(g_bus);
}

// ---------------------------------------------------------------------------------------------
// The folder picker: the desktop portal, or zenity / kdialog when there is no portal

static struct { int done; uint32_t response; char path[4096]; } pick;
static int pick_response(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    pick.done = 1;
    if (sd_bus_message_read(m, "u", &pick.response) < 0) { pick.response = 2; return 0; }
    if (sd_bus_message_enter_container(m, 'a', "{sv}") < 0) return 0;
    while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
        const char *key = NULL;
        sd_bus_message_read(m, "s", &key);
        if (key && !strcmp(key, "uris") && sd_bus_message_enter_container(m, 'v', "as") > 0) {
            if (sd_bus_message_enter_container(m, 'a', "s") > 0) {
                const char *uri = NULL;
                if (sd_bus_message_read(m, "s", &uri) > 0 && uri) rl_uri_path(uri, pick.path, sizeof pick.path);
                while (sd_bus_message_read(m, "s", &uri) > 0) {}
                sd_bus_message_exit_container(m);
            }
            sd_bus_message_exit_container(m);
        } else sd_bus_message_skip(m, "v");
        sd_bus_message_exit_container(m);
    }
    sd_bus_message_exit_container(m);
    return 0;
}
// 1 picked (path in pick.path), 0 cancelled, -1 no usable portal.
static int pick_with_portal(void) {
    if (!g_bus) return -1;
    const char *me = NULL;
    if (sd_bus_get_unique_name(g_bus, &me) < 0 || !me) return -1;
    char sender[128], token[48], handle[256];
    snprintf(sender, sizeof sender, "%s", me + 1);
    for (char *c = sender; *c; c++) if (*c == '.') *c = '_';
    snprintf(token, sizeof token, "redeye%u", (unsigned)now_ms());
    snprintf(handle, sizeof handle, "/org/freedesktop/portal/desktop/request/%s/%s", sender, token);
    memset(&pick, 0, sizeof pick);
    sd_bus_slot *slot = NULL;
    if (sd_bus_match_signal(g_bus, &slot, NULL, handle, "org.freedesktop.portal.Request", "Response", pick_response, NULL) < 0) return -1;
    sd_bus_message *m = NULL, *reply = NULL;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    int r = sd_bus_message_new_method_call(g_bus, &m, "org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop",
                                           "org.freedesktop.portal.FileChooser", "OpenFile");
    if (r >= 0) r = sd_bus_message_append(m, "ss", "", T("Where should Redeye save screenshots?"));
    if (r >= 0) r = sd_bus_message_append(m, "a{sv}", 3, "handle_token", "s", token, "directory", "b", 1, "modal", "b", 1);
    if (r >= 0) r = sd_bus_call(g_bus, m, 5000000, &err, &reply);
    sd_bus_error_free(&err);
    sd_bus_message_unref(reply);
    sd_bus_message_unref(m);
    if (r < 0) { sd_bus_slot_unref(slot); return -1; }
    // The dialog is another program's window; keep ours alive while it is open.
    while (!pick.done && !g_signal) if (ui_wait(500) < 0) break;
    sd_bus_slot_unref(slot);
    if (!pick.done) return 0;
    if (pick.response == 2) return -1;            // the portal itself failed
    return (pick.response == 0 && pick.path[0]) ? 1 : 0;
}
static int pick_with_tool(void) {
    const char *cmd = NULL;
    if (on_path("zenity")) {
        // The title goes inside single quotes: drop any the translation has.
        static char zen[400];
        char title[200];
        snprintf(title, sizeof title, "%s", T("Where should Redeye save screenshots?"));
        for (char *q = title; *q; q++) if (*q == '\'') *q = ' ';
        snprintf(zen, sizeof zen, "zenity --file-selection --directory --title='%s' 2>/dev/null", title);
        cmd = zen;
    }
    else if (on_path("kdialog")) cmd = "kdialog --getexistingdirectory \"$HOME\" 2>/dev/null";
    if (!cmd) return -1;
    FILE *p = popen(cmd, "r");
    if (!p) return -1;
    int fd = fileno(p);
    size_t n = 0;
    pick.path[0] = 0;
    for (;;) {
        struct pollfd pfd = { fd, POLLIN, 0 };
        if (poll(&pfd, 1, 100) > 0) {
            ssize_t got = read(fd, pick.path + n, sizeof pick.path - 1 - n);
            if (got <= 0) break;
            n += (size_t)got;
        }
        ui_wait(0);
    }
    pclose(p);
    while (n > 0 && (pick.path[n - 1] == '\n' || pick.path[n - 1] == '\r')) n--;
    pick.path[n] = 0;
    return n > 0 ? 1 : 0;
}
// Asks for a folder. Writes its path to `out` and returns its length; 0 when cancelled.
int64_t redeye_choose_folder(uint8_t *out, size_t cap) {
    int r = getenv("REDEYE_NO_PORTAL") ? -1 : pick_with_portal();
    if (r < 0) r = pick_with_tool();
    if (r <= 0) return 0;
    size_t n = strlen(pick.path);
    if (n == 0 || n > cap) return 0;
    memcpy(out, pick.path, n);
    return (int64_t)n;
}

// ---------------------------------------------------------------------------------------------
// Start at login: an XDG autostart entry (~/.config/autostart/redeye.desktop), which sessions
// managed by systemd or uwsm, and most desktops, run at login

static void autostart_file(char *out, size_t cap) {
    const char *cfg = getenv("XDG_CONFIG_HOME");
    if (cfg && *cfg) snprintf(out, cap, "%s/autostart/redeye.desktop", cfg);
    else snprintf(out, cap, "%s/.config/autostart/redeye.desktop", home());
}
static int32_t autostart_enabled(void) {
    char p[1100];
    autostart_file(p, sizeof p);
    return access(p, F_OK) == 0 ? 1 : 0;
}
int32_t redeye_login_enabled(void) { return autostart_enabled(); }
int32_t redeye_login_set(int32_t on) {
    char p[1100], dir[1100];
    autostart_file(p, sizeof p);
    if (!on) return (unlink(p) == 0 || errno == ENOENT) ? 0 : 1;
    snprintf(dir, sizeof dir, "%s", p);
    char *slash = strrchr(dir, '/');
    if (slash) *slash = 0;
    make_dirs(dir);
    FILE *f = fopen(p, "w");
    if (!f) return 1;
    fprintf(f, "[Desktop Entry]\nType=Application\nName=Redeye\nComment=Screenshots, without accounts\n"
               "Exec=env REDEYE_LOGIN=1 \"%s\" app\nTerminal=false\nX-GNOME-Autostart-enabled=true\n", exe_path());
    return fclose(f) == 0 ? 0 : 1;
}

// Global shortcuts belong to the compositor on Wayland. GNOME and KDE hand them out (keys_linux.c):
// `spec` is only what Redeye suggests there. Elsewhere Settings shows the line to add to the config.
static void keys_pressed(void) { redeye_post_action(ACT_AREA, 0); }
static void keys_changed(void) {
    settings_refresh();
    if (ob.built) { onboard_key(); if (ob.win.open) win_draw(&ob.win); }
}
int32_t redeye_shortcut_set(const uint8_t *spec, size_t len) {
    char s[96];
    snprintf(s, sizeof s, "%.*s", (int)(len < sizeof s ? len : 0), (const char *)spec);
    rl_keys_start(s, T("Capture an area, a window or the whole screen"), keys_pressed, keys_changed);
    return 0;
}
// The desktop's own dialog records the key, so there is never one to take from here.
int64_t redeye_shortcut_take(uint8_t *out, size_t cap) { (void)out; (void)cap; return 0; }

// ---------------------------------------------------------------------------------------------
// Self-update. The core decides when (src/update.blood); this fetches, checks and installs.
// Only the copy from the release tarball in the home folder updates itself: a file the user
// owns, in a folder the user can write. A package manager's copy is left to the package manager.
//
// Linux has no system signature for programs, so the check is the SHA-256 that the manifest
// names, and the manifest comes from GitHub over HTTPS. The new binary must also run and report
// exactly the version the manifest announced before it replaces the old one.
//
// HTTPS goes through the system's libcurl, loaded when first needed: packaged copies never
// update themselves, so they do not need it, and a system without it simply does not self-update.

typedef struct {
    void *(*init)(void);
    int (*setopt)(void *, int, ...);
    int (*perform)(void *);
    int (*getinfo)(void *, int, ...);
    void (*cleanup)(void *);
} Curl;
// The option numbers are part of libcurl's stable ABI (curl/curl.h).
enum {
    CO_WRITEDATA = 10001, CO_URL = 10002, CO_USERAGENT = 10018, CO_WRITEFUNCTION = 20011,
    CO_TIMEOUT = 13, CO_FAILONERROR = 45, CO_FOLLOWLOCATION = 52, CO_MAXREDIRS = 68, CO_CONNECTTIMEOUT = 78,
    CO_NOSIGNAL = 99, CO_PROTOCOLS = 181, CO_REDIR_PROTOCOLS = 182,
    CI_RESPONSE_CODE = 0x200002, CP_HTTP = 1, CP_HTTPS = 2,
};
static const Curl *curl_lib(void) {
    static Curl c;
    static int state;   // 0 not tried, 1 loaded, -1 absent
    if (state == 0) {
        state = -1;
        void *lib = dlopen("libcurl.so.4", RTLD_NOW | RTLD_LOCAL);
        if (!lib) lib = dlopen("libcurl-gnutls.so.4", RTLD_NOW | RTLD_LOCAL);
        if (lib) {
            c.init = (void *(*)(void))dlsym(lib, "curl_easy_init");
            c.setopt = (int (*)(void *, int, ...))dlsym(lib, "curl_easy_setopt");
            c.perform = (int (*)(void *))dlsym(lib, "curl_easy_perform");
            c.getinfo = (int (*)(void *, int, ...))dlsym(lib, "curl_easy_getinfo");
            c.cleanup = (void (*)(void *))dlsym(lib, "curl_easy_cleanup");
            if (c.init && c.setopt && c.perform && c.getinfo && c.cleanup) state = 1;
        }
    }
    return state == 1 ? &c : NULL;
}

typedef struct { uint8_t *data; size_t len, cap, max; int over; } Blob;
static size_t blob_write(char *p, size_t size, size_t count, void *ud) {
    Blob *b = ud;
    size_t n = size * count;
    if (b->len + n > b->max) { b->over = 1; return 0; }
    if (b->len + n > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 65536;
        while (cap < b->len + n) cap *= 2;
        uint8_t *d = realloc(b->data, cap);
        if (!d) return 0;
        b->data = d; b->cap = cap;
    }
    memcpy(b->data + b->len, p, n);
    b->len += n;
    return n;
}
// Fetches an address of at most `max` bytes. 0 ok (the caller frees b->data), 1 failed, 2 too big.
// Waits for the server: only for a process of its own (fetch).
// HTTPS only, redirects included; plain http is accepted for this machine alone (tests).
static int fetch_now(const char *url, size_t max, long seconds, Blob *b) {
    memset(b, 0, sizeof *b);
    b->max = max;
    int local = !strncmp(url, "http://127.0.0.1", 16) || !strncmp(url, "http://localhost", 16);
    if (strncmp(url, "https://", 8) != 0 && !local) return 1;
    const Curl *c = curl_lib();
    if (!c) return 1;
    void *h = c->init();
    if (!h) return 1;
    char agent[64];
    snprintf(agent, sizeof agent, "Redeye/%s (Linux)", g_version[0] ? g_version : "0");
    long protocols = local ? (long)(CP_HTTP | CP_HTTPS) : (long)CP_HTTPS;
    c->setopt(h, CO_URL, url);
    c->setopt(h, CO_USERAGENT, agent);
    c->setopt(h, CO_FOLLOWLOCATION, 1L);
    c->setopt(h, CO_MAXREDIRS, 8L);
    c->setopt(h, CO_PROTOCOLS, protocols);
    c->setopt(h, CO_REDIR_PROTOCOLS, protocols);
    c->setopt(h, CO_FAILONERROR, 1L);
    c->setopt(h, CO_NOSIGNAL, 1L);
    c->setopt(h, CO_CONNECTTIMEOUT, 8L);
    c->setopt(h, CO_TIMEOUT, seconds);
    c->setopt(h, CO_WRITEFUNCTION, blob_write);
    c->setopt(h, CO_WRITEDATA, b);
    int rc = c->perform(h);
    long status = 0;
    c->getinfo(h, CI_RESPONSE_CODE, &status);
    c->cleanup(h);
    if (rc == 0 && status == 200 && b->len > 0) return 0;
    int over = b->over;
    free(b->data);
    memset(b, 0, sizeof *b);
    return over ? 2 : 1;
}

// The same from a child process, so that the app goes on answering however slow the server is. 3 when
// it was given up because somebody wants something from the app: that goes first, and the look for an
// update comes back a little later.
static int fetch_wanted(void) { return g_signal || g_qhead != g_qtail; }
static int fetch(const char *url, size_t max, long seconds, Blob *b) {
    memset(b, 0, sizeof *b);
    b->max = max;
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) != 0) return 1;
    pid_t app = getpid(), pid = fork();
    if (pid < 0) { close(fds[0]); close(fds[1]); return 1; }
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() != app) _exit(1);
        signal(SIGTERM, SIG_DFL); signal(SIGINT, SIG_DFL); signal(SIGPIPE, SIG_DFL);
        Blob got;
        int rc = fetch_now(url, max, seconds, &got);
        if (rc == 0 && write_all(fds[1], got.data, got.len) != 0) rc = 1;
        _exit(rc);
    }
    close(fds[1]);
    fcntl(fds[0], F_SETFL, O_NONBLOCK);
    uint64_t until = now_ms() + (uint64_t)seconds * 1000 + 2000;
    int stop = 0, bad = 0;
    static uint8_t part[65536];
    for (;;) {
        ssize_t r = read(fds[0], part, sizeof part);
        if (r == 0) break;
        if (r > 0) { if (blob_write((char *)part, 1, (size_t)r, b) != (size_t)r) { bad = 1; break; } }
        else if (errno != EAGAIN && errno != EINTR) { bad = 1; break; }
        if (now_ms() >= until) { bad = 1; break; }
        if (g_bus) {   // the app
            if (ui_wait(r > 0 ? 0 : 20) < 0) stop = 1;
            bus_drain(rl_keys_bus());
            if (stop || fetch_wanted()) { stop = 1; break; }
        } else if (r <= 0) { struct pollfd f = { fds[0], POLLIN, 0 }; poll(&f, 1, 200); }
    }
    close(fds[0]);
    if (stop || bad) kill(pid, SIGKILL);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    int rc = stop ? 3 : bad ? 1 : WIFEXITED(status) ? WEXITSTATUS(status) : 1;
    if (rc != 0) { free(b->data); memset(b, 0, sizeof *b); }
    if (rc == 3 && (!g_update_at || g_update_at > now_ms() + 60000)) g_update_at = now_ms() + 60000;
    return rc;
}

// Fetches a small text file. Returns its length, 0 when it could not be fetched, -1 when it
// does not fit, -2 when it was given up for something more urgent.
int64_t redeye_http_get(const uint8_t *url, size_t url_n, uint8_t *out, size_t cap) {
    char address[2048];
    if (url_n == 0 || url_n >= sizeof address) return 0;
    memcpy(address, url, url_n); address[url_n] = 0;
    Blob b;
    int rc = fetch(address, cap, 20, &b);
    if (rc == 2) return -1;
    if (rc == 3) return -2;
    if (rc != 0) return 0;
    memcpy(out, b.data, b.len);
    int64_t n = (int64_t)b.len;
    free(b.data);
    return n;
}

// SHA-256 (FIPS 180-4), as lowercase hex.
static void sha256_hex(const uint8_t *data, size_t len, char out[65]) {
    static const uint32_t K[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2 };
    uint32_t h[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    #define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))
    size_t total = len + 1 + 8;
    size_t blocks = (total + 63) / 64;
    for (size_t bi = 0; bi < blocks; bi++) {
        uint8_t blk[64];
        for (size_t i = 0; i < 64; i++) {
            size_t at = bi * 64 + i;
            if (at < len) blk[i] = data[at];
            else if (at == len) blk[i] = 0x80;
            else if (at >= blocks * 64 - 8) blk[i] = (uint8_t)(((uint64_t)len * 8) >> ((blocks * 64 - 1 - at) * 8));
            else blk[i] = 0;
        }
        uint32_t w[64];
        for (int i = 0; i < 16; i++) w[i] = (uint32_t)blk[i * 4] << 24 | (uint32_t)blk[i * 4 + 1] << 16 | (uint32_t)blk[i * 4 + 2] << 8 | blk[i * 4 + 3];
        for (int i = 16; i < 64; i++) {
            uint32_t s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; i++) {
            uint32_t t1 = hh + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
            uint32_t t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }
    #undef ROR
    for (int i = 0; i < 8; i++) snprintf(out + i * 8, 9, "%08x", h[i]);
}

// The running program's file, with links resolved, read once at the first call (after an update
// /proc says the old file is deleted).
static const char *exe_real(void) {
    static char p[PATH_MAX];
    if (!p[0] && !realpath(exe_path(), p)) snprintf(p, sizeof p, "%s", exe_path());
    return p;
}

// Which download this copy takes, or nothing when it does not update itself: it belongs to a
// package manager (anything outside a folder the user owns and can write), it sits in a source
// checkout, or the system has no libcurl or tar.
int64_t redeye_update_platform(uint8_t *out, size_t cap) {
    const char *exe = exe_real();
    struct stat st_exe, st_dir;
    if (exe[0] != '/' || lstat(exe, &st_exe) != 0 || !S_ISREG(st_exe.st_mode) || st_exe.st_uid != getuid()) return 0;
    static const char *system_places[] = { "/usr/", "/opt/", "/nix/", "/gnu/", "/bin/", "/sbin/", "/lib", "/snap/", "/var/", "/app/", "/run/" };
    for (size_t i = 0; i < sizeof system_places / sizeof system_places[0]; i++)
        if (!strncmp(exe, system_places[i], strlen(system_places[i]))) return 0;
    char dir[PATH_MAX];
    snprintf(dir, sizeof dir, "%s", exe);
    char *slash = strrchr(dir, '/');
    if (!slash || slash == dir) return 0;
    *slash = 0;
    if (stat(dir, &st_dir) != 0 || st_dir.st_uid != getuid() || access(dir, W_OK | X_OK) != 0 || access(exe, W_OK) != 0) return 0;
    // A copy built in a source checkout updates with git, not from a release. The walk stops at
    // the home folder, which some people keep under git themselves.
    if (!getenv("REDEYE_UPDATE_URL")) {
        char up[PATH_MAX];
        snprintf(up, sizeof up, "%s", dir);
        while (up[0] && strcmp(up, home()) != 0) {
            char git[PATH_MAX + 8];
            snprintf(git, sizeof git, "%s/.git", up);
            if (access(git, F_OK) == 0) return 0;
            char *s = strrchr(up, '/');
            if (!s || s == up) break;
            *s = 0;
        }
    }
    if (!curl_lib() || !on_path("tar")) return 0;
    struct utsname u;
    if (uname(&u) != 0) return 0;
    const char *name = !strcmp(u.machine, "x86_64") ? "linux_x86_64"
                     : (!strcmp(u.machine, "aarch64") || !strcmp(u.machine, "arm64")) ? "linux_aarch64" : NULL;
    if (!name) return 0;
    size_t n = strlen(name);
    if (n > cap) return 0;
    memcpy(out, name, n);
    return (int64_t)n;
}

// Runs a program and waits at most `seconds`. Returns its exit status, -1 when it could not
// run or took too long. Its standard output goes to `out` when given.
static int run_tool(char *const argv[], char *out, size_t cap, int seconds) {
    int fds[2] = { -1, -1 };
    if (out && pipe(fds) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) { if (out) { close(fds[0]); close(fds[1]); } return -1; }
    if (pid == 0) {
        int null = open("/dev/null", O_RDWR);
        dup2(null, 0);
        dup2(out ? fds[1] : null, 1);
        dup2(null, 2);
        if (out) { close(fds[0]); close(fds[1]); }
        execvp(argv[0], argv);
        _exit(127);
    }
    size_t n = 0;
    uint64_t until = now_ms() + (uint64_t)seconds * 1000;
    if (out) {
        close(fds[1]);
        out[0] = 0;
        for (;;) {
            uint64_t now = now_ms();
            struct pollfd f = { fds[0], POLLIN, 0 };
            if (now >= until || poll(&f, 1, (int)(until - now)) <= 0) break;
            ssize_t r = read(fds[0], out + n, cap - 1 - n);
            if (r <= 0) break;
            n += (size_t)r;
            out[n] = 0;
            if (n >= cap - 1) break;
        }
        close(fds[0]);
    }
    int status = 0;
    for (;;) {
        pid_t w = waitpid(pid, &status, WNOHANG);
        if (w == pid) return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        if (w < 0 && errno != EINTR) return -1;
        if (now_ms() >= until) { kill(pid, SIGKILL); waitpid(pid, &status, 0); return -1; }
        usleep(20000);
    }
}
static int remove_one(const char *path, const struct stat *st, int flag, struct FTW *ftw) {
    (void)st; (void)flag; (void)ftw;
    return remove(path);
}
static void remove_tree(const char *path) { nftw(path, remove_one, 16, FTW_DEPTH | FTW_PHYS); }

// Downloads the release tarball, checks it and puts its `redeye` in place of the running file.
// The caller relaunches on 0. 1 download, 2 checksum, 3 unpack, 6 version, 7 could not replace, 8 given
// up for something more urgent, or because another Redeye is at it.
// Until the final rename nothing of the installed copy is touched.
static int install_now(const char *address, const char *want_sha, const char *want_version) {
    Blob b;
    int rc = fetch(address, 256u * 1024 * 1024, 300, &b);
    if (rc != 0) return rc == 3 ? 8 : 1;
    char got_sha[65];
    sha256_hex(b.data, b.len, got_sha);
    if (strcmp(got_sha, want_sha) != 0) { free(b.data); return 2; }

    // Unpack beside the installed file, so the swap is a rename within one filesystem.
    const char *exe = exe_real();
    char work[PATH_MAX], file[PATH_MAX + 32], fresh[PATH_MAX + 300];
    snprintf(work, sizeof work, "%s", exe);
    char *slash = strrchr(work, '/');
    if (!slash) { free(b.data); return 3; }
    snprintf(slash + 1, sizeof work - (size_t)(slash + 1 - work), ".redeye-update-XXXXXX");
    if (!mkdtemp(work)) { free(b.data); return 3; }
    snprintf(file, sizeof file, "%s/update.tar.gz", work);
    FILE *f = fopen(file, "wb");
    int wrote = f && fwrite(b.data, 1, b.len, f) == b.len;
    if (f && fclose(f) != 0) wrote = 0;
    free(b.data);
    char *tar[] = { "tar", "-xzf", file, "-C", work, "--no-same-owner", NULL };
    if (!wrote || run_tool(tar, NULL, 0, 60) != 0) { remove_tree(work); return 3; }
    // The binary is `redeye` at the top of the tarball or inside its one folder.
    struct stat st_new;
    snprintf(fresh, sizeof fresh, "%s/redeye", work);
    if (lstat(fresh, &st_new) != 0 || !S_ISREG(st_new.st_mode)) {
        fresh[0] = 0;
        DIR *d = opendir(work);
        struct dirent *e;
        while (d && (e = readdir(d))) {
            if (e->d_name[0] == '.') continue;
            char try[PATH_MAX + 300];
            snprintf(try, sizeof try, "%s/%s/redeye", work, e->d_name);
            if (lstat(try, &st_new) == 0 && S_ISREG(st_new.st_mode)) { snprintf(fresh, sizeof fresh, "%s", try); break; }
        }
        if (d) closedir(d);
        if (!fresh[0]) { remove_tree(work); return 3; }
    }
    if (chmod(fresh, 0755) != 0) { remove_tree(work); return 3; }

    // It must run here and be exactly the version that was announced.
    char said[128], expect[80];
    char *ask[] = { fresh, "version", NULL };
    rc = run_tool(ask, said, sizeof said, 10);
    size_t sn = strlen(said);
    while (sn > 0 && (said[sn - 1] == '\n' || said[sn - 1] == '\r' || said[sn - 1] == ' ')) said[--sn] = 0;
    snprintf(expect, sizeof expect, "redeye %s", want_version);
    if (rc != 0 || strcmp(said, expect) != 0) { remove_tree(work); return 6; }

    if (rename(fresh, exe) != 0) { remove_tree(work); return 7; }
    remove_tree(work);
    return 0;
}
int32_t redeye_update_install(const uint8_t *url, size_t url_n, const uint8_t *sha, size_t sha_n,
                              const uint8_t *version, size_t version_n) {
    char address[2048], want_sha[80], want_version[48];
    if (url_n == 0 || url_n >= sizeof address || sha_n >= sizeof want_sha || version_n == 0 || version_n >= sizeof want_version) return 1;
    memcpy(address, url, url_n); address[url_n] = 0;
    for (size_t i = 0; i < sha_n; i++) want_sha[i] = (char)tolower(sha[i]);
    want_sha[sha_n] = 0;
    memcpy(want_version, version, version_n); want_version[version_n] = 0;

    // One at a time: the folder of the program is the lock, until this returns.
    char folder[PATH_MAX];
    snprintf(folder, sizeof folder, "%s", exe_real());
    char *end = strrchr(folder, '/');
    if (!end) return 3;
    end[end == folder] = 0;
    int lock = open(folder, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (lock < 0) return 3;
    int rc = 8;
    if (flock(lock, LOCK_EX | LOCK_NB) == 0) {
        // Replaced since this process started: there is nothing left to do but to start that one.
        struct stat run, now;
        int done = stat("/proc/self/exe", &run) == 0 && stat(exe_real(), &now) == 0 && (run.st_ino != now.st_ino || run.st_dev != now.st_dev);
        rc = done ? 0 : install_now(address, want_sha, want_version);
    }
    close(lock);
    return rc;
}

// Starts this program again in place of the running one: after an update that is the new file.
// Quiet, as at login: no Settings window.
void redeye_relaunch(void) {
    const char *exe = exe_real();
    tray_stop();
    if (g_bus) {
        sd_bus_release_name(g_bus, BUS_NAME);
        sd_bus_flush_close_unref(g_bus);
        g_bus = NULL;
    }
    for (int i = 0; i < g_nth; i++) old_add(g_th[i]->file);
    setenv("REDEYE_LOGIN", "1", 1);
    char *argv[] = { "redeye", "app", NULL };
    execv(exe, argv);
    _exit(1);
}
