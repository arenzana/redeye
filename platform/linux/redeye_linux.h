// Shared between the two Linux host files: host_linux.c (Wayland connection, capture, clipboard,
// the capture overlay, input routing) and ui_linux.c (the tray app: event loop, tray item,
// Settings, the walkthrough, the corner preview).
#ifndef REDEYE_LINUX_H
#define REDEYE_LINUX_H

#include <stddef.h>
#include <stdint.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#define RL_MAX_OUTPUTS 16
typedef struct {
    struct wl_output *out;
    struct zxdg_output_v1 *xdg;
    int32_t lx, ly, lw, lh;      // logical geometry (xdg-output)
    int32_t mode_w, mode_h, px, py, int_scale, transform;
    char name[64];
} RlOutput;

extern struct wl_display *rl_dpy;
extern struct wl_compositor *rl_comp;
extern struct wl_shm *rl_shm;
extern struct wl_seat *rl_seat;
extern struct zwlr_layer_shell_v1 *rl_layer_shell;
extern struct wp_viewporter *rl_viewporter;
extern struct xdg_wm_base *rl_wm_base;
extern struct wl_data_device_manager *rl_data_mgr;
extern struct zxdg_decoration_manager_v1 *rl_decoration;
extern RlOutput rl_out[RL_MAX_OUTPUTS];
extern int rl_nout;
extern int rl_last_output;       // the display the last capture came from

int rl_ensure(void);             // 0 when a Wayland session is there
int rl_pump(int ms);             // read and dispatch Wayland events for up to ms (-1: block)
int rl_shm_file(size_t size);
int rl_debug(void);

struct _PangoLayout;
struct _cairo;

// Input goes to whichever of our surfaces has the pointer or the keyboard.
// RL_WHEEL carries the distance scrolled in x and y instead of a position.
enum { RL_ENTER, RL_MOTION, RL_DOWN, RL_UP, RL_LEAVE, RL_WHEEL };
typedef void (*RlPointerFn)(void *ud, int kind, double x, double y, uint32_t button, uint32_t serial);
typedef void (*RlKeyFn)(void *ud, xkb_keysym_t sym, int shift);
void rl_input_add(struct wl_surface *surf, RlPointerFn ptr, RlKeyFn key, void *ud, const char *cursor);
void rl_input_remove(struct wl_surface *surf);
// For a surface that is typed into (the canvas). `typed` gets every press and repeat: either a key
// (`sym`, with ch the character it stands for when Ctrl is held) or one typed character (sym 0),
// after dead keys. `focus` hears when the keyboard comes and goes.
enum { RL_CTRL = 1, RL_SHIFT = 2, RL_ALT = 4 };
typedef void (*RlTypedFn)(xkb_keysym_t sym, uint32_t mods, uint32_t ch);
void rl_input_typing(struct wl_surface *surf, RlTypedFn typed, void (*focus)(int on));
int rl_key_repeat(void);         // sends a repeat that is due; ms until the next, -1 when none
void rl_cursor(struct wl_surface *surf, const char *name);
uint64_t rl_now(void);           // milliseconds, for timeouts

int rl_pointer_output(void);     // the display under the pointer, -1 when the compositor will not say
double rl_output_scale(int i);   // pixels per point of a display, fractions included

// While scrolling capture runs with no room for its bar outside the area, a strip of the area is
// kept out of the frames (scroll_linux.c).
void rl_scroll_adjust(int64_t *y, int64_t *h);

// Drawing in the Redeye look (ui_linux.c). A buffer frees itself once the compositor is done with it.
struct _cairo_surface;
struct wl_buffer *rl_buffer(int w, int h, struct _cairo_surface **cs);
double rl_text(struct _cairo *cr, const char *s, double x, double y, double size, int strong, uint32_t color);
double rl_text_width(const char *s, double size, int strong);
double rl_button_width(const char *label);
void rl_button(struct _cairo *cr, const char *label, double x, double y, double w, double h, int main, int hover, int down);
void rl_panel(struct _cairo *cr, double w, double h);
void rl_language(struct _PangoLayout *lay);
void rl_uri(const char *path, char *out, size_t cap);
const uint8_t *rl_thumb_png(size_t *len);

// Puts data on the clipboard under one MIME type, served by a background process. 0 on success.
int rl_copy(const char *mime, const uint8_t *data, size_t len);

// The agent request card (host_linux.c), for the confirm step.
#define RL_CARD_W 340
struct _cairo;
int rl_request_active(void);
int rl_request_seen(void);
double rl_request_card(struct _cairo *cr, double x, double y, int draw, const char *footer);

// The text in the current language, and its two-letter code (platform/common/strings.c).
const char *redeye_tr(const char *english);
const char *redeye_lang(void);

void redeye_post_action(uint32_t action, int32_t only_if_idle);

#endif
