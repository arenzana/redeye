// Turning Redeye's GNOME Shell extension on and off (packaging/gnome; what it does is asked for in
// shell_linux.c). The .deb and the .rpm bring its files, under /usr/share. A copy in the home folder
// updates itself, one file at a time, so it carries them inside and writes them where GNOME looks.
// GNOME lists new extensions only when the person logs in.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <glib-object.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <systemd/sd-bus.h>
#include <unistd.h>

#include "redeye_linux.h"

#define UUID "redeye@arenzana.org"
#define SYSTEM_DIR "/usr/share/gnome-shell/extensions/" UUID
extern const char rl_ext_metadata[], rl_ext_code[];

// GNOME's settings, from the library that every GNOME has.
static struct {
    int ok;
    void *(*source)(void); void *(*lookup)(void *, const char *, gboolean); void (*schema_unref)(void *);
    void *(*make)(const char *); gchar **(*strv)(void *, const char *); gboolean (*set_strv)(void *, const char *, const gchar *const *);
    gboolean (*flag)(void *, const char *); void (*sync)(void);
} gio;
static void *shell_settings(void) {
    static int tried;
    if (!tried) {
        tried = 1;
        void *lib = dlopen("libgio-2.0.so.0", RTLD_NOW | RTLD_LOCAL);
        if (lib) {
            *(void **)&gio.source = dlsym(lib, "g_settings_schema_source_get_default");
            *(void **)&gio.lookup = dlsym(lib, "g_settings_schema_source_lookup");
            *(void **)&gio.schema_unref = dlsym(lib, "g_settings_schema_unref");
            *(void **)&gio.make = dlsym(lib, "g_settings_new");
            *(void **)&gio.strv = dlsym(lib, "g_settings_get_strv");
            *(void **)&gio.set_strv = dlsym(lib, "g_settings_set_strv");
            *(void **)&gio.flag = dlsym(lib, "g_settings_get_boolean");
            *(void **)&gio.sync = dlsym(lib, "g_settings_sync");
            gio.ok = gio.source && gio.lookup && gio.schema_unref && gio.make && gio.strv && gio.set_strv && gio.flag && gio.sync;
        }
    }
    void *all = gio.ok ? gio.source() : NULL;
    void *schema = all ? gio.lookup(all, "org.gnome.shell", TRUE) : NULL;
    if (!schema) return NULL;    // g_settings_new would end the program
    gio.schema_unref(schema);
    return gio.make("org.gnome.shell");
}
static int listed(void *s, const char *key) {
    gchar **v = gio.strv(s, key);
    int on = v && g_strv_contains((const gchar *const *)v, UUID);
    g_strfreev(v);
    return on;
}
static void list(void *s, const char *key, int on) {
    if (listed(s, key) == on) return;
    gchar **v = gio.strv(s, key);
    guint n = g_strv_length(v), k = 0;
    const gchar **out = g_new0(const gchar *, n + 2);
    for (guint i = 0; i < n; i++) if (strcmp(v[i], UUID) != 0) out[k++] = v[i];
    if (on) out[k++] = UUID;
    gio.set_strv(s, key, out);
    g_free(out);
    g_strfreev(v);
}

// The major version of the GNOME Shell that runs, 0 when none does.
static int shell_major(void) {
    static int known = -1;
    if (known >= 0) return known;
    known = 0;
    char *v = NULL;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    if (!rl_layer_shell && rl_desk_bus() &&
        sd_bus_get_property_string(rl_desk_bus(), "org.gnome.Shell", "/org/gnome/Shell", "org.gnome.Shell", "ShellVersion", &err, &v) >= 0) known = atoi(v);
    sd_bus_error_free(&err);
    free(v);
    return known;
}
static int made_for(int major) {
    char want[16];
    snprintf(want, sizeof want, "\"%d\"", major);
    const char *at = strstr(rl_ext_metadata, "\"shell-version\"");
    return at && strstr(at, want) != NULL;
}

static int program(char *out, size_t cap) {
    ssize_t n = readlink("/proc/self/exe", out, cap - 1);
    if (n <= 0 || (size_t)n >= cap - 1) return 0;
    out[n] = 0;
    char *gone = strstr(out, " (deleted)");   // replaced by an update: the new one is at the same place
    if (gone && !gone[10]) *gone = 0;
    return out[0] == '/';
}
static int from_package(void) {
    char p[4096];
    return program(p, sizeof p) && !strcmp(p, "/usr/bin/redeye") && access(SYSTEM_DIR "/extension.js", R_OK) == 0;
}
static int home_dir(char *out, size_t cap) {
    const char *data = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
    int n = data && data[0] == '/' ? snprintf(out, cap, "%s/gnome-shell/extensions/" UUID, data)
                                   : home && home[0] == '/' ? snprintf(out, cap, "%s/.local/share/gnome-shell/extensions/" UUID, home) : -1;
    return n > 0 && (size_t)n < cap;
}
static const char *const FILES[] = { "metadata.json", "extension.js", "program" };
static void files_text(int i, const char *version, GString *out) {
    char p[4096];
    if (i == 0) {
        const char *at = strstr(rl_ext_metadata, "@VERSION@");
        g_string_append_len(out, rl_ext_metadata, at - rl_ext_metadata);
        g_string_append(out, version);
        g_string_append(out, at + 9);
    } else if (i == 1) g_string_append(out, rl_ext_code);
    else if (program(p, sizeof p)) g_string_append_printf(out, "%s\n", p);
}
// Writes the files that are not as they should be. 1 when all are.
static int files_put(const char *version) {
    char dir[3800], path[4096], tmp[4200];
    if (!home_dir(dir, sizeof dir) || g_mkdir_with_parents(dir, 0755) != 0) return 0;
    int ok = 1;
    for (int i = 0; i < 3 && ok; i++) {
        GString *want = g_string_new(NULL);
        files_text(i, version, want);
        snprintf(path, sizeof path, "%s/%s", dir, FILES[i]);
        snprintf(tmp, sizeof tmp, "%s.new", path);
        gchar *have = NULL;
        if (want->len == 0) ok = 0;
        else if (!g_file_get_contents(path, &have, NULL, NULL) || strcmp(have, want->str) != 0) {
            FILE *f = fopen(tmp, "we");
            ok = f && fwrite(want->str, 1, want->len, f) == want->len;
            if (f && fclose(f) != 0) ok = 0;
            if (ok) ok = chmod(tmp, 0644) == 0 && rename(tmp, path) == 0;
            if (!ok) unlink(tmp);
        }
        g_free(have);
        g_string_free(want, TRUE);
    }
    return ok;
}
static void files_remove(void) {
    char dir[3800], path[4096];
    if (!home_dir(dir, sizeof dir)) return;
    for (int i = 0; i < 3; i++) { snprintf(path, sizeof path, "%s/%s", dir, FILES[i]); unlink(path); }
    rmdir(dir);
}

int rl_ext_state(const char *version) {
    int major = shell_major();
    void *s = major ? shell_settings() : NULL;
    if (!s) return RL_EXT_NONE;
    int on = listed(s, "enabled-extensions") && !listed(s, "disabled-extensions"), stopped = gio.flag(s, "disable-user-extensions");
    g_object_unref(s);
    if (!made_for(major)) return RL_EXT_OTHER_GNOME;
    if (!on) return RL_EXT_OFF;
    if (stopped) return RL_EXT_STOPPED;
    if (rl_shell_here() != 1) return RL_EXT_LOG_OUT;
    return version && version[0] && strcmp(version, rl_shell_version()) != 0 ? RL_EXT_OLD : RL_EXT_ON;
}
int rl_ext_set(int on, const char *version) {
    void *s = shell_major() ? shell_settings() : NULL;
    if (!s) return 0;
    int ok = 1;
    if (from_package()) files_remove();       // GNOME would take an older copy in the home folder instead
    else if (on) ok = files_put(version);
    if (ok) {
        list(s, "enabled-extensions", on);
        if (on) list(s, "disabled-extensions", 0);
        gio.sync();
    }
    if (!on && !from_package()) files_remove();
    g_object_unref(s);
    // Where GNOME knew the extension already it starts or ends at once.
    for (uint64_t end = rl_now() + 800; ok && (rl_shell_here() == 1) != on && rl_now() < end;) usleep(50000);
    return ok;
}
// After an update: the files of this version, for the next time the person logs in.
void rl_ext_refresh(const char *version) {
    void *s = shell_major() && !from_package() ? shell_settings() : NULL;
    if (!s) return;
    if (listed(s, "enabled-extensions")) files_put(version);
    g_object_unref(s);
}
