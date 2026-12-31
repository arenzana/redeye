// What Redeye asks a desktop over D-Bus where the compositor has no protocol for it: a picture of the
// screen (the Screenshot portal, on GNOME and KDE Plasma), KDE's windows and pointer (a KWin script)
// and whether the session is locked. Nothing here runs on Hyprland or sway.
#define _GNU_SOURCE
#include <cairo.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <systemd/sd-bus.h>
#include <unistd.h>
#include <wayland-client.h>

#include "redeye_linux.h"

#define PORTAL "org.freedesktop.portal.Desktop"
#define PORTAL_PATH "/org/freedesktop/portal/desktop"

// One connection for all of it, apart from the app's own (ui_linux.c): commands need it too.
static sd_bus *g_desk;
static int g_named;   // the portal knows us as org.arenzana.redeye
sd_bus *rl_desk_bus(void) {
    static int tried;
    if (tried) return g_desk;
    tried = 1;
    if (sd_bus_open_user(&g_desk) < 0) { g_desk = NULL; return NULL; }
    g_named = rl_portal_register(g_desk);
    return g_desk;
}
// Tells the portal which app this is, so that its permissions and shortcuts are kept under Redeye's
// name. Needs Redeye's desktop entry to be installed; without it, or on an older portal, the call
// fails and the portal goes by what it can see itself.
int rl_portal_register(sd_bus *bus) {
    sd_bus_message *reply = NULL;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    int r = sd_bus_call_method(bus, PORTAL, PORTAL_PATH, "org.freedesktop.host.portal.Registry", "Register",
                               &err, &reply, "sa{sv}", "org.arenzana.redeye", 0);
    if (rl_debug()) fprintf(stderr, "redeye: portal registration: %s\n", r < 0 ? (err.message ? err.message : "failed") : "ok");
    sd_bus_error_free(&err);
    sd_bus_message_unref(reply);
    return r >= 0;
}

// Waits for `*done`, keeping the bus and the Wayland connection served. 0 when it came.
static int desk_wait(const int *done, int ms) {
    uint64_t end = rl_now() + (uint64_t)ms;
    while (!*done) {
        int r = sd_bus_process(g_desk, NULL);
        if (r < 0) return -1;
        if (r > 0) continue;
        uint64_t now = rl_now();
        if (now >= end) return -1;
        if (rl_dpy && rl_prepare(rl_dpy) < 0) return -1;
        if (rl_dpy) wl_display_flush(rl_dpy);
        int ev = sd_bus_get_events(g_desk);
        struct pollfd f[2] = { { sd_bus_get_fd(g_desk), ev < 0 ? POLLIN : (short)ev, 0 }, { rl_dpy ? wl_display_get_fd(rl_dpy) : -1, POLLIN, 0 } };
        int left = (int)(end - now);
        poll(f, 2, left < 250 ? left : 250);
        if (rl_dpy) {
            if (f[1].revents & POLLIN) wl_display_read_events(rl_dpy); else wl_display_cancel_read(rl_dpy);
            if (wl_display_dispatch_pending(rl_dpy) < 0) return -1;
        }
    }
    return 0;
}

// ---------------------------------------------------------------------------------------------
// Portal requests: a call that returns at once, and a Response signal when the person or the
// desktop has decided

typedef struct { int done; uint32_t response; RlPortalReader read; void *ud; } Request;
static int on_response(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    Request *q = ud;
    q->done = 1;
    if (sd_bus_message_read(m, "u", &q->response) < 0) { q->response = 2; return 0; }
    if (!q->read || sd_bus_message_enter_container(m, 'a', "{sv}") < 0) return 0;
    while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
        const char *key = NULL;
        sd_bus_message_read(m, "s", &key);
        if (!key || !q->read(key, m, q->ud)) sd_bus_message_skip(m, "v");
        sd_bus_message_exit_container(m);
    }
    return 0;
}
void rl_portal_token(char *out, size_t cap) {
    static unsigned n;
    snprintf(out, cap, "redeye%d_%u", (int)getpid(), ++n);
}
// Sends `m` (whose options name `token` as the handle_token) and waits for the answer. The
// response: 0 yes, 1 the person said no, 2 it ended some other way; -1 when the call itself failed.
int rl_portal_request(sd_bus_message *m, const char *token, RlPortalReader read, void *ud, int ms) {
    const char *me = NULL;
    if (sd_bus_get_unique_name(g_desk, &me) < 0 || !me) return -1;
    char sender[128], handle[300];
    snprintf(sender, sizeof sender, "%s", me + 1);
    for (char *c = sender; *c; c++) if (*c == '.') *c = '_';
    snprintf(handle, sizeof handle, "/org/freedesktop/portal/desktop/request/%s/%s", sender, token);
    Request q = { 0, 2, read, ud };
    sd_bus_slot *slot = NULL;
    if (sd_bus_match_signal(g_desk, &slot, PORTAL, handle, "org.freedesktop.portal.Request", "Response", on_response, &q) < 0) return -1;
    sd_bus_message *reply = NULL;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    int r = sd_bus_call(g_desk, m, 25000000, &err, &reply);
    if (r < 0 && rl_debug()) fprintf(stderr, "redeye: portal: %s\n", err.message ? err.message : strerror(-r));
    sd_bus_error_free(&err);
    sd_bus_message_unref(reply);
    int waited = r < 0 ? -1 : desk_wait(&q.done, ms);
    sd_bus_slot_unref(slot);
    if (r < 0) return -1;
    if (rl_debug()) fprintf(stderr, "redeye: portal answered %d\n", waited < 0 ? -2 : (int)q.response);
    return waited < 0 ? 2 : (int)q.response;
}

static int hex(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
void rl_uri_path(const char *uri, char *out, size_t cap) {
    out[0] = 0;
    if (strncmp(uri, "file://", 7) != 0) return;
    const char *p = strchr(uri + 7, '/');   // skips a host name, if any
    if (!p) return;
    size_t n = 0;
    for (; *p && n + 1 < cap; p++) {
        if (*p == '%' && hex(p[1]) >= 0 && hex(p[2]) >= 0) { out[n++] = (char)(hex(p[1]) * 16 + hex(p[2])); p += 2; }
        else out[n++] = *p;
    }
    out[n] = 0;
}

static int read_uri(const char *key, sd_bus_message *m, void *ud) {
    const char *uri = NULL;
    if (strcmp(key, "uri") != 0 || sd_bus_message_read(m, "v", "s", &uri) < 0 || !uri) return 0;
    rl_uri_path(uri, ud, 4096);
    return 1;
}
static int ask_shot(char path[4096]) {
    char token[64];
    path[0] = 0;
    rl_portal_token(token, sizeof token);
    sd_bus_message *m = NULL;
    int r = sd_bus_message_new_method_call(g_desk, &m, PORTAL, PORTAL_PATH, "org.freedesktop.portal.Screenshot", "Screenshot");
    if (r >= 0) r = sd_bus_message_append(m, "sa{sv}", "", 2, "handle_token", "s", token, "interactive", "b", 0);
    r = r < 0 ? -1 : rl_portal_request(m, token, read_uri, path, 120000);
    sd_bus_message_unref(m);
    return r;
}
// The file the portal left, only if it is a plain file of ours.
static int our_file(const char *path) {
    struct stat s;
    return path[0] && lstat(path, &s) == 0 && S_ISREG(s.st_mode) && s.st_uid == getuid();
}
// What the person has said about Redeye and screenshots: 'y'es, 'n'o, 'a'sk every time, or 0 when it
// has not been asked yet (or cannot be known).
static char shot_permission(void) {
    sd_bus_message *reply = NULL;
    char said = 0;
    if (sd_bus_call_method(g_desk, "org.freedesktop.impl.portal.PermissionStore", "/org/freedesktop/impl/portal/PermissionStore",
                           "org.freedesktop.impl.portal.PermissionStore", "Lookup", NULL, &reply, "ss", "screenshot", "screenshot") >= 0 &&
        sd_bus_message_enter_container(reply, 'a', "{sas}") > 0) {
        while (sd_bus_message_enter_container(reply, 'e', "sas") > 0) {
            const char *app = NULL, *v = NULL;
            sd_bus_message_read(reply, "s", &app);
            int ours = app && !strcmp(app, "org.arenzana.redeye");
            if (sd_bus_message_enter_container(reply, 'a', "s") > 0) {
                while (sd_bus_message_read(reply, "s", &v) > 0) if (ours && !said && v) said = v[0];
                sd_bus_message_exit_container(reply);
            }
            sd_bus_message_exit_container(reply);
        }
    }
    sd_bus_message_unref(reply);
    return said;
}
// A picture of the whole desktop, every display in it. The desktop asks the person the first time.
// 0 ok, 1 no portal, 3 failed, 6 not allowed. The portal leaves the picture in a file (in the
// Pictures folder on GNOME): that file, and nothing else, is removed.
int rl_portal_shot(cairo_surface_t **out) {
    *out = NULL;
    if (getenv("REDEYE_NO_PORTAL") || !rl_desk_bus()) return 1;
    char path[4096];
    char said = g_named ? shot_permission() : 'y';
    if (said == 'n') return 6;
    if (said == 0) {
        // The question. GNOME shows it only while a window of ours is in front. The picture that
        // comes with the answer still has the question fading out in it: a second one is taken.
        RlFocus *f = rl_layer_shell ? NULL : rl_focus_open();
        int got = ask_shot(path);
        rl_focus_close(f);
        if (our_file(path)) unlink(path);
        if (got != 0) return got < 0 ? 1 : shot_permission() == 'n' ? 6 : 3;
        int never = 0;
        desk_wait(&never, 500);
    }
    // Not while there may be a question to answer: the pointer is needed for that.
    int hide = g_named && shot_permission() == 'y';
    if (hide) rl_pointer_hide();
    int got = ask_shot(path);
    if (hide) rl_pointer_show();
    if (got < 0) return 1;
    if (got == 1) return 6;
    if (got != 0 || !our_file(path)) return 3;
    cairo_surface_t *im = cairo_image_surface_create_from_png(path);
    unlink(path);
    cairo_format_t f = cairo_image_surface_get_format(im);
    if (cairo_surface_status(im) != CAIRO_STATUS_SUCCESS || (f != CAIRO_FORMAT_ARGB32 && f != CAIRO_FORMAT_RGB24)) {
        cairo_surface_destroy(im);
        return 3;
    }
    if (rl_debug()) fprintf(stderr, "redeye: portal picture %dx%d\n", cairo_image_surface_get_width(im), cairo_image_surface_get_height(im));
    *out = im;
    return 0;
}

// ---------------------------------------------------------------------------------------------
// KDE Plasma: KWin gives other programs no list of windows, but runs a script that can send one

// Whether KWin is the compositor this process is connected to (and not some other session's).
static int on_kwin(void) {
    static int known = -1;
    if (known >= 0) return known;
    known = 0;
    if (!rl_dpy || !rl_desk_bus()) return 0;
    sd_bus_creds *c = NULL;
    if (sd_bus_get_name_creds(g_desk, "org.kde.KWin", SD_BUS_CREDS_PID, &c) < 0) return 0;
    pid_t kwin = 0;
    if (sd_bus_creds_get_pid(c, &kwin) < 0) kwin = 0;
    sd_bus_creds_unref(c);
    struct ucred u;
    socklen_t n = sizeof u;
    if (!kwin || getsockopt(wl_display_get_fd(rl_dpy), SOL_SOCKET, SO_PEERCRED, &u, &n) != 0) return 0;
    if (u.pid == kwin) return known = 1;
    // In a Plasma session the socket was opened by kwin_wayland_wrapper, which started KWin.
    char path[64], stat[512];
    snprintf(path, sizeof path, "/proc/%d/stat", (int)kwin);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t got = fd < 0 ? 0 : read(fd, stat, sizeof stat - 1);
    if (fd >= 0) close(fd);
    stat[got > 0 ? got : 0] = 0;
    char *p = strrchr(stat, ')');
    int parent = 0;
    if (p && sscanf(p + 1, " %*c %d", &parent) == 1 && parent > 1 && parent == u.pid) known = 1;
    return known;
}

// Front to back, what is showing now. `popup` marks menus, panels, windows fading out and the like: not windows a person would
// name, but still something of an app that is never to be captured.
static const char KWIN_SCRIPT[] =
    "var out = [], all = workspace.stackingOrder, act = workspace.currentActivity;\n"
    "for (var i = all.length - 1; i >= 0; i--) {\n"
    "  var w = all[i], here = w.onAllDesktops, g = w.frameGeometry;\n"
    "  if (w.minimized || w.hidden || w.desktopWindow) continue;\n"
    "  for (var k = 0; !here && k < w.desktops.length; k++) here = w.desktops[k] == workspace.currentDesktop;\n"
    "  if (!here || (w.activities.length > 0 && w.activities.indexOf(act) < 0)) continue;\n"
    "  out.push({ id: String(w.internalId), app: String(w.desktopFileName || w.resourceClass || ''), title: String(w.caption),\n"
    "    popup: !!(w.deleted || w.dock || w.popupWindow || w.tooltip || w.notification || w.onScreenDisplay), x: g.x, y: g.y, w: g.width, h: g.height });\n"
    "}\n"
    "callDBus('%s', '/org/arenzana/Redeye/Windows', 'org.arenzana.Redeye.Windows', 'Put',\n"
    "  JSON.stringify({ cursor: { x: workspace.cursorPos.x, y: workspace.cursorPos.y }, windows: out }));\n";

static struct { int done; char *json; } kw;
static int kwin_put(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    const char *s = NULL, *from = sd_bus_message_get_sender(m), *owner = NULL;
    sd_bus_creds *c = NULL;
    // Only KWin's own word counts.
    if (sd_bus_get_name_creds(g_desk, "org.kde.KWin", SD_BUS_CREDS_UNIQUE_NAME, &c) >= 0) sd_bus_creds_get_unique_name(c, &owner);
    int ok = from && owner && !strcmp(from, owner) && sd_bus_message_read(m, "s", &s) >= 0 && s;
    sd_bus_creds_unref(c);
    if (ok) { free(kw.json); kw.json = strdup(s); kw.done = 1; }
    return sd_bus_reply_method_return(m, "");
}
static const sd_bus_vtable kwin_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Put", "s", "", kwin_put, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END,
};
// {"cursor": {x, y}, "windows": [...]} in global points, to be freed; NULL when this is not KDE or
// KWin did not answer.
char *rl_kwin_state(void) {
    if (!on_kwin()) return NULL;
    static int listening;
    if (!listening && sd_bus_add_object_vtable(g_desk, NULL, "/org/arenzana/Redeye/Windows", "org.arenzana.Redeye.Windows", kwin_vtable, NULL) < 0) return NULL;
    listening = 1;
    const char *rt = getenv("XDG_RUNTIME_DIR"), *me = NULL;
    if (sd_bus_get_unique_name(g_desk, &me) < 0 || !me) return NULL;
    char path[1024], name[64], obj[64];
    snprintf(path, sizeof path, "%s/redeye-windows-XXXXXX", rt && *rt ? rt : "/tmp");
    int fd = mkostemp(path, O_CLOEXEC);
    if (fd < 0) return NULL;
    dprintf(fd, KWIN_SCRIPT, me);
    close(fd);
    rl_portal_token(name, sizeof name);
    kw.done = 0;
    sd_bus_message *reply = NULL;
    int32_t id = -1;
    if (sd_bus_call_method(g_desk, "org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting", "loadScript", NULL, &reply, "ss", path, name) >= 0)
        sd_bus_message_read(reply, "i", &id);
    sd_bus_message_unref(reply);
    if (id >= 0) {
        snprintf(obj, sizeof obj, "/Scripting/Script%d", id);
        if (sd_bus_call_method(g_desk, "org.kde.KWin", obj, "org.kde.kwin.Script", "run", NULL, NULL, "") >= 0) desk_wait(&kw.done, 2000);
        sd_bus_call_method(g_desk, "org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting", "unloadScript", NULL, NULL, "s", name);
    }
    unlink(path);
    if (rl_debug()) fprintf(stderr, "redeye: KWin %s\n", kw.done ? "gave its windows" : "gave no windows");
    if (!kw.done) return NULL;
    char *j = kw.json;
    kw.json = NULL;
    return j;
}

// ---------------------------------------------------------------------------------------------
// GNOME and KDE lock the screen themselves, and say so here

int rl_desk_locked(void) {
    if (!rl_desk_bus()) return 0;
    static const char *who[][2] = { { "org.gnome.ScreenSaver", "/org/gnome/ScreenSaver" }, { "org.freedesktop.ScreenSaver", "/org/freedesktop/ScreenSaver" } };
    for (int i = 0; i < 2; i++) {
        sd_bus_message *m = NULL, *reply = NULL;
        int on = 0;
        if (sd_bus_message_new_method_call(g_desk, &m, who[i][0], who[i][1], who[i][0], "GetActive") >= 0) {
            sd_bus_message_set_auto_start(m, 0);
            if (sd_bus_call(g_desk, m, 2000000, NULL, &reply) >= 0) sd_bus_message_read(reply, "b", &on);
        }
        sd_bus_message_unref(reply);
        sd_bus_message_unref(m);
        if (on) return 1;
    }
    return 0;
}

// To the terminal, and as a notification when there is none: a capture started from the tray or a key
// would otherwise end without a word.
void rl_tell(const char *english) {
    const char *said = redeye_tr(english);
    fprintf(stderr, "redeye: %s\n", said);
    if (isatty(2) || !rl_desk_bus()) return;
    sd_bus_message *m = NULL;
    const char *who = "org.freedesktop.Notifications";
    if (sd_bus_message_new_method_call(g_desk, &m, who, "/org/freedesktop/Notifications", who, "Notify") >= 0 &&
        sd_bus_message_append(m, "susssasa{sv}i", "Redeye", 0u, "", "Redeye", said, 0, 1, "transient", "b", 1, 6000) >= 0)
        sd_bus_call(g_desk, m, 2000000, NULL, NULL);
    sd_bus_message_unref(m);
}

// The core's way to say why a command ended. 0 when there is a terminal: the core prints it there.
int32_t redeye_tell(const uint8_t *text, size_t n) {
    char said[1024];
    if (isatty(2)) return 0;
    if (n >= sizeof said) n = sizeof said - 1;
    memcpy(said, text, n);
    said[n] = 0;
    rl_whole_utf8(said);
    rl_tell(said);
    return 1;
}
