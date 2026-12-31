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
    // What the compositor says now. The fields above follow at the start of the next capture, so that
    // nothing moves under one that is going on.
    int32_t now_x, now_y, now_w, now_h;
    uint32_t id;
    int known, gone;
} RlOutput;

struct wp_viewport;
extern struct wl_display *rl_dpy;
extern struct wl_compositor *rl_comp;
extern struct wl_shm *rl_shm;
extern struct wl_seat *rl_seat;
extern struct zwlr_layer_shell_v1 *rl_layer_shell;
extern struct wp_viewporter *rl_viewporter;
extern struct xdg_wm_base *rl_wm_base;
extern struct wl_data_device_manager *rl_data_mgr;
extern struct zxdg_decoration_manager_v1 *rl_decoration;
extern struct xdg_activation_v1 *rl_activation;
extern RlOutput rl_out[RL_MAX_OUTPUTS];
extern int rl_nout;
extern int rl_last_output;       // the display the last capture came from

int rl_ensure(void);             // 0 when a Wayland session is there
int rl_pump(int ms);             // read and dispatch Wayland events for up to ms (-1: block)
int rl_prepare(struct wl_display *dpy);   // before waiting for events; -1 when the connection is dead
void rl_whole_utf8(char *s);              // drops a last character that was cut in half
int rl_shm_file(size_t size);
int rl_send_all(int fd, const void *data, size_t len);   // to another app; 0 when it took all of it
void rl_vanish(struct wl_surface *surf, struct wp_viewport *view);   // clear, and shown so
int rl_only_one(const char *what);   // see host_linux.c
int rl_picking(void);            // the capture overlay is open
int rl_pick_wait(int ms);          // waits for the next event during a pick; -1 to give it up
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
void rl_cursor(struct wl_surface *surf, const char *name);   // "": no cursor
void rl_pointer_hide(void);      // for the moment of a picture, where there is layer-shell
void rl_pointer_show(void);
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
const uint8_t *rl_thumb_png(size_t *len);   // of the preview the last action came from
int rl_previews_hide(void);              // out of the next picture, in whichever process they are; nests
int rl_previews_back(void);              // 1 when they were away since
void rl_thumb_scroll(int start);         // the previews go away for a scrolling capture, or come back
void rl_thumb_scroll_until(int pidfd, int pid);   // back when that process ends; takes the descriptor

// Desktops without the wlroots protocols (portal_linux.c). `rl_portal_shot` gives the whole desktop as
// one picture; `rl_kwin_state` KDE's windows and pointer as JSON, to be freed.
typedef struct sd_bus sd_bus;
typedef struct sd_bus_message sd_bus_message;
typedef int (*RlPortalReader)(const char *key, sd_bus_message *m, void *ud);   // 1 when it read the variant
sd_bus *rl_desk_bus(void);
int rl_portal_register(sd_bus *bus);
void rl_portal_token(char *out, size_t cap);
int rl_portal_request(sd_bus_message *m, const char *token, RlPortalReader read, void *ud, int ms);
int rl_portal_shot(struct _cairo_surface **out);
void rl_tell(const char *english);     // says why something could not be done, in the person's language
char *rl_kwin_state(void);
int rl_desk_locked(void);
// Redeye's GNOME Shell extension (shell_linux.c). Coordinates there are GNOME's: points, or pixels where
// it lays the displays out in pixels; `rl_shell_unit` is how many of them make a point on a display.
char *rl_shell_state(int titles);
int rl_shell_here(void);
const char *rl_shell_version(void);
int rl_shell_place(const char *title, int output, int x, int y);
double rl_shell_unit(int output);
// What GNOME's panels leave free of each display, in points from its top left. 1 when the extension is there.
typedef struct { int x, y, w, h; } RlRoom;
int rl_shell_rooms(RlRoom out[RL_MAX_OUTPUTS]);
// Whether the person turned that extension on, and turning it on and off (extension_linux.c).
enum {
    RL_EXT_NONE,         // this is not GNOME
    RL_EXT_OTHER_GNOME,  // not made for the GNOME that runs
    RL_EXT_OFF,
    RL_EXT_STOPPED,      // on, but GNOME's switch for all extensions is off
    RL_EXT_LOG_OUT,      // on, and GNOME runs it from the next login
    RL_EXT_OLD,          // works, but GNOME still runs the one of another version
    RL_EXT_ON,
};
int rl_ext_state(const char *version);
int rl_ext_set(int on, const char *version);
void rl_ext_refresh(const char *version);
void rl_uri_path(const char *uri, char *out, size_t cap);

// An ordinary window of a fixed size without a title bar, for desktops without layer-shell (GNOME):
// the desktop decides where it goes, unless rl_shell_place was asked before with the same title, which
// has to be the only one in the process then, and `quiet` given: such a window does not come to the front
// for the keyboard. With `full`, a full-screen window on that display. `sized` comes
// with the size whenever it has to be drawn, `closed` when the desktop takes it away.
struct xdg_surface;
struct xdg_toplevel;
typedef struct RlPlain RlPlain;
struct RlPlain {
    struct xdg_surface *xs;
    struct xdg_toplevel *top;
    int w, h;
    void (*sized)(RlPlain *p, int w, int h);
    void (*closed)(RlPlain *p);
};
void rl_plain_open(RlPlain *p, struct wl_surface *surf, const char *title, int w, int h, struct wl_output *full, int quiet,
                   void (*sized)(RlPlain *p, int w, int h), void (*closed)(RlPlain *p));
void rl_plain_size(RlPlain *p, int w, int h);   // from now on; the next picture has to have it
void rl_plain_close(RlPlain *p);
// The global shortcut where the desktop hands them out (keys_linux.c).
void rl_keys_start(const char *spec, const char *label, void (*pressed)(void), void (*changed)(void));
sd_bus **rl_keys_bus(void);
int rl_keys_offered(void);
const char *rl_keys_text(void);
void rl_keys_quiet(int on);
void rl_keys_change(void);
// One display as a running stream, for scrolling capture without a screen copy protocol (cast_linux.c).
const char *rl_cast_open(int index);   // NULL, or why it could not start
int rl_cast_on(void);
int rl_cast_frame(uint8_t **px, int64_t *w, int64_t *h);
void rl_cast_close(void);
int rl_screen_copy(void);        // 1 when the compositor itself hands out pictures of the screen
int rl_wlroots(void);            // 1 on compositors with the wlroots protocols (Hyprland, sway)

// A one-pixel window that takes the keyboard for a moment (focus_linux.c).
typedef struct RlFocus RlFocus;
RlFocus *rl_focus_open(void);
int rl_focus_has(const RlFocus *f);
int rl_focus_output(RlFocus *f);
int rl_focus_receive(RlFocus *f, const char *mime, int fd);
int rl_focus_serve(RlFocus *f, const char *const *mimes, int n, const uint8_t *data, size_t len, int ready);
void rl_focus_later(RlFocus *f, int ready);   // for the clipboard, when the keyboard is not to be had yet
void rl_focus_close(RlFocus *f);
// What lets a new window come to the front: given by whoever started Redeye, or by the shortcut
// portal. Good for one window; NULL when there is none.
const char *rl_activation_token(void);
void rl_activation_set(const char *token);

// Puts data on the clipboard under one MIME type, served by a background process. 0 on success.
int rl_copy(const char *mime, const uint8_t *data, size_t len);
struct zwlr_data_control_manager_v1 *rl_ext_control(struct wl_registry *r, uint32_t name);

// The agent request card (host_linux.c), for the confirm step.
#define RL_CARD_W 340
struct _cairo;
int rl_request_active(void);
int rl_agent_run(void);              // this process takes a picture for an agent
int rl_request_seen(void);
double rl_request_card(struct _cairo *cr, double x, double y, int draw, const char *footer);

// The text in the current language, and its two-letter code (platform/common/strings.c).
const char *redeye_tr(const char *english);
const char *redeye_lang(void);

void redeye_post_action(uint32_t action, int32_t only_if_idle);

#endif
