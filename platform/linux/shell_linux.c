// Redeye's GNOME Shell extension (packaging/gnome), which answers what GNOME tells no program: the open
// windows and the pointer, and puts Redeye's own windows where they belong. Without it, or when it is not
// the one this Redeye was made with, everything here says no and Redeye does what it did before.
// How far either side can trust the other is in docs/GNOME-EXTENSION.md.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <systemd/sd-bus.h>
#include <unistd.h>
#include <wayland-client.h>

#include "redeye_linux.h"

#define NAME "org.arenzana.Redeye.Shell"
#define PATH "/org/arenzana/Redeye/Shell"
// The same number as in packaging/gnome/extension.js; see there for when it changes.
#define PROTOCOL 1
#define ANSWER_US 1500000

// Who answers under the extension's name: its unique name, only when that is the process that runs this
// Wayland display. Any program can take the name, and could say that no password manager is open.
static int shell_owner(sd_bus *bus, char *out, size_t cap) {
    if (!rl_dpy || !bus) return 0;
    sd_bus_creds *c = NULL;
    if (sd_bus_get_name_creds(bus, NAME, SD_BUS_CREDS_PID | SD_BUS_CREDS_UNIQUE_NAME, &c) < 0) return 0;
    pid_t pid = 0;
    const char *unique = NULL;
    struct ucred u = {0};
    socklen_t n = sizeof u;
    int ok = sd_bus_creds_get_pid(c, &pid) >= 0 && pid > 0 && sd_bus_creds_get_unique_name(c, &unique) >= 0 && unique &&
             getsockopt(wl_display_get_fd(rl_dpy), SOL_SOCKET, SO_PEERCRED, &u, &n) == 0 && u.pid == pid;
    if (ok) snprintf(out, cap, "%s", unique);
    sd_bus_creds_unref(c);
    if (!ok && rl_debug()) fprintf(stderr, "redeye: the GNOME extension's name belongs to another program\n");
    return ok;
}
// A call to the extension; the reply is the caller's to unref. NULL when there is none, or in time.
static sd_bus_message *shell_call(const char *method, const char *types, const char *title, int a, int b) {
    sd_bus *bus = getenv("REDEYE_NO_EXTENSION") ? NULL : rl_desk_bus();
    char who[128];
    if (rl_layer_shell || !shell_owner(bus, who, sizeof who)) return NULL;
    sd_bus_message *m = NULL, *reply = NULL;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    int r = sd_bus_message_new_method_call(bus, &m, who, PATH, NAME, method);
    if (r >= 0) r = title ? sd_bus_message_append(m, types, title, a, b) : sd_bus_message_append(m, types, a);
    if (r >= 0) r = sd_bus_call(bus, m, ANSWER_US, &err, &reply);
    if (r < 0 && rl_debug()) fprintf(stderr, "redeye: GNOME extension: %s\n", err.message ? err.message : strerror(-r));
    sd_bus_error_free(&err);
    sd_bus_message_unref(m);
    return r < 0 ? NULL : reply;
}

static char g_said[32];          // the version the extension came with
const char *rl_shell_version(void) { return g_said; }
// What the extension says now, as JSON to be freed; titles only when they are needed. NULL when there is
// no extension that this Redeye understands.
char *rl_shell_state(int titles) {
    sd_bus_message *reply = shell_call("Windows", "b", NULL, titles != 0, 0);
    const char *s = NULL;
    char *out = NULL;
    if (reply && sd_bus_message_read(reply, "s", &s) >= 0 && s) {
        int protocol = 0;
        g_said[0] = 0;
        if (rl_debug()) fprintf(stderr, "redeye: GNOME says %s\n", s);
        // The extension writes these two first, so they can be read without going through the windows.
        sscanf(s, "{\"protocol\":%d,\"version\":\"%31[^\"]\"", &protocol, g_said);
        if (protocol == PROTOCOL) out = strdup(s);
        else if (rl_debug()) fprintf(stderr, "redeye: the GNOME extension speaks %d, not %d\n", protocol, PROTOCOL);
    }
    sd_bus_message_unref(reply);
    return out;
}
// 1 when the extension works with this Redeye, 2 when one answers that does not, 0 when none does.
int rl_shell_here(void) {
    g_said[0] = 0;
    char *s = rl_shell_state(0);
    free(s);
    return s ? 1 : g_said[0] ? 2 : 0;
}
// Has this process's window with that title put at a point of the display, in points from its top left,
// above the others and without the keyboard: at once, or when it appears. 1 when it will be.
int rl_shell_place(const char *title, int output, int x, int y) {
    if (output < 0 || output >= rl_nout) return 0;
    double k = rl_shell_unit(output);
    sd_bus_message *reply = shell_call("Place", "sii", title, rl_out[output].lx + (int)(x * k), rl_out[output].ly + (int)(y * k));
    int ok = 0;
    if (reply) sd_bus_message_read(reply, "b", &ok);
    sd_bus_message_unref(reply);
    return ok;
}
