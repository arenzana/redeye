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
extern RlOutput rl_out[RL_MAX_OUTPUTS];
extern int rl_nout;
extern int rl_last_output;       // the display the last capture came from

int rl_ensure(void);             // 0 when a Wayland session is there
int rl_pump(int ms);             // read and dispatch Wayland events for up to ms (-1: block)
int rl_shm_file(size_t size);
int rl_debug(void);

// Input goes to whichever of our surfaces has the pointer or the keyboard.
enum { RL_ENTER, RL_MOTION, RL_DOWN, RL_UP, RL_LEAVE };
typedef void (*RlPointerFn)(void *ud, int kind, double x, double y, uint32_t button, uint32_t serial);
typedef void (*RlKeyFn)(void *ud, xkb_keysym_t sym, int shift);
void rl_input_add(struct wl_surface *surf, RlPointerFn ptr, RlKeyFn key, void *ud, const char *cursor);
void rl_input_remove(struct wl_surface *surf);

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
