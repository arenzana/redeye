// The global shortcut where the desktop hands them out: org.freedesktop.portal.GlobalShortcuts, on
// GNOME and KDE Plasma. The desktop asks the person, keeps the key and tells us when it is pressed;
// Redeye only suggests one. On Hyprland and sway the key stays a line in the compositor's config.
//
// All of it is asynchronous on a connection of its own, served by the app's loop (ui_linux.c), so
// the tray and the windows keep working while the desktop's own dialog is open.
#define _GNU_SOURCE
#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <systemd/sd-bus.h>
#include <unistd.h>

#include "redeye_linux.h"

#define PORTAL "org.freedesktop.portal.Desktop"
#define PORTAL_PATH "/org/freedesktop/portal/desktop"
#define KEYS "org.freedesktop.portal.GlobalShortcuts"
#define KEY_ID "capture"

static struct {
    sd_bus *bus;
    uint32_t version;            // 0: the desktop does not offer shortcuts
    char session[256], prefer[96], label[160], key[128];
    int bound;                   // BindShortcuts has been answered in this session
    int busy, want, quiet;       // want: bind as soon as there is a session
    sd_bus_slot *answer;
    void (*pressed)(void);
    void (*changed)(void);
} k;

// Whether a key was given before: then it is asked for again at the start, which the desktop answers
// without a dialog. Without it nothing is asked until the person presses the button.
static void marker(char *out, size_t cap) {
    const char *state = getenv("XDG_STATE_HOME"), *home = getenv("HOME");
    if (state && *state) snprintf(out, cap, "%s/redeye/shortcut", state);
    else snprintf(out, cap, "%s/.local/state/redeye/shortcut", home ? home : "");
}
static void mark(int on) {
    char path[4096];
    marker(path, sizeof path);
    if (!on) { unlink(path); return; }
    char *dir = strrchr(path, '/');
    *dir = 0; mkdir(path, 0700); *dir = '/';
    int fd = open(path, O_CREAT | O_WRONLY | O_CLOEXEC, 0600);
    if (fd >= 0) close(fd);
}

// "cmd+shift+2" as the portal writes it: "LOGO+SHIFT+2".
static void portal_trigger(const char *spec, char *out, size_t cap) {
    char s[96];
    // Meta+Shift+S is Spectacle's on KDE, and Spectacle would win.
    const char *desk = getenv("XDG_CURRENT_DESKTOP");
    snprintf(s, sizeof s, "%s", *spec ? spec : desk && strcasestr(desk, "KDE") ? "ctrl+alt+s" : "super+shift+s");
    size_t n = 0;
    out[0] = 0;
    char *save = NULL;
    for (char *p = strtok_r(s, "+ ", &save); p; p = strtok_r(NULL, "+ ", &save)) {
        for (char *c = p; *c; c++) *c = (char)tolower((unsigned char)*c);
        const char *name = !strcmp(p, "cmd") || !strcmp(p, "command") || !strcmp(p, "super") || !strcmp(p, "win") || !strcmp(p, "meta") ? "LOGO"
                         : !strcmp(p, "ctrl") || !strcmp(p, "control") ? "CTRL" : !strcmp(p, "alt") || !strcmp(p, "option") || !strcmp(p, "opt") ? "ALT"
                         : !strcmp(p, "shift") ? "SHIFT" : !strcmp(p, "print") ? "Print" : p;
        char fkey[8];
        if (name == p && p[0] == 'f' && isdigit((unsigned char)p[1])) { snprintf(fkey, sizeof fkey, "F%.3s", p + 1); name = fkey; }
        if (n + strlen(name) + 2 >= cap) return;
        n += (size_t)snprintf(out + n, cap - n, "%s%s", n ? "+" : "", name);
    }
}

// GNOME writes "Press <Shift><Super>s": shown as Shift+Super+S. KDE's "Ctrl+Alt+S" stays as it is.
static void key_name(const char *v, char *out, size_t cap) {
    const char *p = strchr(v, '<');
    size_t n = 0;
    out[0] = 0;
    if (!p) { snprintf(out, cap, "%s", v); return; }
    while (*p == '<') {
        const char *end = strchr(p, '>');
        if (!end || n + (size_t)(end - p) + 2 > cap) return;
        n += (size_t)snprintf(out + n, cap - n, "%.*s+", (int)(end - p - 1), p + 1);
        p = end + 1;
    }
    snprintf(out + n, cap - n, "%s", p);
    if (p[0] && !p[1]) out[n] = (char)toupper((unsigned char)out[n]);
}

// Reads a(sa{sv}) and keeps our shortcut's key. 1 when ours is in it.
static int read_shortcuts(sd_bus_message *m) {
    int found = 0;
    k.key[0] = 0;
    if (sd_bus_message_enter_container(m, 'a', "(sa{sv})") < 0) return 0;
    while (sd_bus_message_enter_container(m, 'r', "sa{sv}") > 0) {
        const char *id = NULL, *name = NULL, *v = NULL;
        sd_bus_message_read(m, "s", &id);
        int ours = id && !strcmp(id, KEY_ID);
        found |= ours;
        if (sd_bus_message_enter_container(m, 'a', "{sv}") >= 0) {
            while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
                sd_bus_message_read(m, "s", &name);
                if (ours && name && !strcmp(name, "trigger_description") && sd_bus_message_read(m, "v", "s", &v) >= 0) key_name(v ? v : "", k.key, sizeof k.key);
                else sd_bus_message_skip(m, "v");
                sd_bus_message_exit_container(m);
            }
            sd_bus_message_exit_container(m);
        }
        sd_bus_message_exit_container(m);
    }
    sd_bus_message_exit_container(m);
    return found;
}

static void drop_answer(void) { k.answer = sd_bus_slot_unref(k.answer); k.busy = 0; }
static int on_sent(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    const sd_bus_error *e = sd_bus_message_get_error(m);
    if (!e) return 0;
    if (rl_debug()) fprintf(stderr, "redeye: shortcut portal: %s\n", e->message ? e->message : e->name);
    drop_answer();
    if (!k.session[0]) k.version = 0;   // no session: this desktop has no shortcuts for us
    k.changed();
    return 0;
}
// Sends a request and has its Response handled by `then`.
static void request(sd_bus_message *m, const char *token, sd_bus_message_handler_t then) {
    const char *me = NULL;
    char sender[128], handle[300];
    if (sd_bus_get_unique_name(k.bus, &me) < 0 || !me) return;
    snprintf(sender, sizeof sender, "%s", me + 1);
    for (char *c = sender; *c; c++) if (*c == '.') *c = '_';
    snprintf(handle, sizeof handle, "/org/freedesktop/portal/desktop/request/%s/%s", sender, token);
    if (k.answer) drop_answer();
    if (sd_bus_match_signal(k.bus, &k.answer, PORTAL, handle, "org.freedesktop.portal.Request", "Response", then, NULL) < 0) return;
    if (sd_bus_call_async(k.bus, NULL, m, on_sent, NULL, 25000000) < 0) { drop_answer(); return; }
    k.busy = 1;
    sd_bus_flush(k.bus);
}

static int on_bound(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    uint32_t response = 2;
    int ours = 0;
    sd_bus_message_read(m, "u", &response);
    if (response == 0 && sd_bus_message_enter_container(m, 'a', "{sv}") >= 0) {
        while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
            const char *name = NULL;
            sd_bus_message_read(m, "s", &name);
            if (name && !strcmp(name, "shortcuts") && sd_bus_message_enter_container(m, 'v', "a(sa{sv})") > 0) { ours = read_shortcuts(m); sd_bus_message_exit_container(m); }
            else sd_bus_message_skip(m, "v");
            sd_bus_message_exit_container(m);
        }
    }
    drop_answer();
    k.bound = ours;
    if (response == 0) mark(ours);
    if (rl_debug()) fprintf(stderr, "redeye: shortcut answered %u: %s\n", response, ours ? (k.key[0] ? k.key : "no key") : "none");
    k.changed();
    return 0;
}
static void bind_key(void) {
    char token[64];
    rl_portal_token(token, sizeof token);
    sd_bus_message *m = NULL;
    if (sd_bus_message_new_method_call(k.bus, &m, PORTAL, PORTAL_PATH, KEYS, "BindShortcuts") >= 0 &&
        sd_bus_message_append(m, "oa(sa{sv})sa{sv}", k.session, 1, KEY_ID, 2, "description", "s", k.label, "preferred_trigger", "s", k.prefer,
                              "", 1, "handle_token", "s", token) >= 0)
        request(m, token, on_bound);
    sd_bus_message_unref(m);
}
static int on_session(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    uint32_t response = 2;
    sd_bus_message_read(m, "u", &response);
    if (response == 0 && sd_bus_message_enter_container(m, 'a', "{sv}") >= 0) {
        while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
            const char *name = NULL, *v = NULL;
            sd_bus_message_read(m, "s", &name);
            if (name && !strcmp(name, "session_handle") && sd_bus_message_read(m, "v", "s", &v) >= 0) snprintf(k.session, sizeof k.session, "%s", v ? v : "");
            else sd_bus_message_skip(m, "v");
            sd_bus_message_exit_container(m);
        }
    }
    drop_answer();
    if (k.session[0] && k.want) { k.want = 0; bind_key(); }
    return 0;
}

static int on_activated(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    const char *session = NULL, *id = NULL;
    uint64_t when = 0;
    if (sd_bus_message_read(m, "ost", &session, &id, &when) < 0 || strcmp(session, k.session) != 0 || strcmp(id, KEY_ID) != 0) return 0;
    if (sd_bus_message_enter_container(m, 'a', "{sv}") >= 0) {
        while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
            const char *name = NULL, *v = NULL;
            sd_bus_message_read(m, "s", &name);
            if (name && !strcmp(name, "activation_token") && sd_bus_message_read(m, "v", "s", &v) >= 0) { if (!k.quiet) rl_activation_set(v); }
            else sd_bus_message_skip(m, "v");
            sd_bus_message_exit_container(m);
        }
    }
    if (rl_debug()) fprintf(stderr, "redeye: shortcut pressed%s\n", k.quiet ? " (ignored)" : "");
    if (!k.quiet) k.pressed();
    return 0;
}
static int on_changed(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    const char *session = NULL;
    if (sd_bus_message_read(m, "o", &session) < 0 || strcmp(session, k.session) != 0) return 0;
    k.bound = read_shortcuts(m);
    mark(k.bound);
    if (rl_debug()) fprintf(stderr, "redeye: shortcut is now %s\n", k.key[0] ? k.key : "none");
    k.changed();
    return 0;
}

// Starts, once, on a desktop that offers shortcuts. `spec` is the key to suggest ("" for the usual
// one), `label` what the desktop's dialog says it does.
void rl_keys_start(const char *spec, const char *label, void (*pressed)(void), void (*changed)(void)) {
    portal_trigger(spec, k.prefer, sizeof k.prefer);
    if (k.bus || rl_wlroots() || getenv("REDEYE_NO_PORTAL")) return;
    k.pressed = pressed; k.changed = changed;
    snprintf(k.label, sizeof k.label, "%s", label);
    if (sd_bus_open_user(&k.bus) < 0) { k.bus = NULL; return; }
    // The desktop keeps the key under the app's name, so it has to know it.
    if (!rl_portal_register(k.bus) ||
        sd_bus_get_property_trivial(k.bus, PORTAL, PORTAL_PATH, KEYS, "version", NULL, 'u', &k.version) < 0 || k.version == 0) {
        k.version = 0;
        k.bus = sd_bus_flush_close_unref(k.bus);
        return;
    }
    sd_bus_match_signal(k.bus, NULL, PORTAL, PORTAL_PATH, KEYS, "Activated", on_activated, NULL);
    sd_bus_match_signal(k.bus, NULL, PORTAL, PORTAL_PATH, KEYS, "ShortcutsChanged", on_changed, NULL);
    char path[4096], token[64], session[64];
    marker(path, sizeof path);
    k.want = access(path, F_OK) == 0;
    rl_portal_token(token, sizeof token);
    rl_portal_token(session, sizeof session);
    sd_bus_message *m = NULL;
    if (sd_bus_message_new_method_call(k.bus, &m, PORTAL, PORTAL_PATH, KEYS, "CreateSession") >= 0 &&
        sd_bus_message_append(m, "a{sv}", 2, "handle_token", "s", token, "session_handle_token", "s", session) >= 0)
        request(m, token, on_session);
    sd_bus_message_unref(m);
}
sd_bus **rl_keys_bus(void) { return &k.bus; }
int rl_keys_offered(void) { return k.bus && k.version > 0; }
// The key as the desktop writes it, "" when there is none.
const char *rl_keys_text(void) { return k.bound ? k.key : ""; }
// Presses that came while a capture was open are not for a second one.
void rl_keys_quiet(int on) { k.quiet = on; }

// The desktop's own dialog: to give Redeye a key, or to change the one it has.
void rl_keys_change(void) {
    if (!rl_keys_offered()) return;
    if (!k.session[0]) { k.want = 1; return; }
    if (k.busy) return;
    if (!k.bound || k.version < 2) { bind_key(); return; }
    sd_bus_message *m = NULL;
    if (sd_bus_message_new_method_call(k.bus, &m, PORTAL, PORTAL_PATH, KEYS, "ConfigureShortcuts") >= 0 &&
        sd_bus_message_append(m, "osa{sv}", k.session, "", 0) >= 0) {
        sd_bus_call_async(k.bus, NULL, m, on_sent, NULL, 25000000);
        sd_bus_flush(k.bus);
    }
    sd_bus_message_unref(m);
}
