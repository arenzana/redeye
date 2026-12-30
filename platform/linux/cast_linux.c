// The picture of one display as a running stream: org.freedesktop.portal.ScreenCast over PipeWire.
// Scrolling capture needs many pictures a second, which the Screenshot portal cannot give. Only used
// where the compositor has no screen copy protocol (KDE Plasma). libpipewire is loaded when first
// needed, so Redeye does not depend on it.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <systemd/sd-bus.h>
#include <unistd.h>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#pragma GCC diagnostic ignored "-Wextra"
#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>
#pragma GCC diagnostic pop

#include "redeye_linux.h"

#define PORTAL "org.freedesktop.portal.Desktop"
#define PORTAL_PATH "/org/freedesktop/portal/desktop"
#define CAST "org.freedesktop.portal.ScreenCast"

#define PW_CALLS(X) X(pw_init) X(pw_thread_loop_new) X(pw_thread_loop_destroy) X(pw_thread_loop_start) X(pw_thread_loop_stop) \
    X(pw_thread_loop_lock) X(pw_thread_loop_unlock) X(pw_thread_loop_get_loop) X(pw_context_new) X(pw_context_destroy) \
    X(pw_context_connect_fd) X(pw_core_disconnect) X(pw_properties_new) X(pw_stream_new) X(pw_stream_destroy) \
    X(pw_stream_add_listener) X(pw_stream_connect) X(pw_stream_update_params) X(pw_stream_dequeue_buffer) X(pw_stream_queue_buffer)
#define MEMBER(name) __typeof__(&name) name;
static struct { PW_CALLS(MEMBER) } pw;

typedef struct { uint32_t node; int32_t x, y, w, h; int placed; } Stream;
static struct {
    int on;
    char session[256], token[512];
    Stream got;
    struct pw_thread_loop *loop;
    struct pw_context *ctx;
    struct pw_core *core;
    struct pw_stream *stream;
    struct spa_hook hook;
    struct spa_video_info_raw format;
    uint8_t *px;                 // the latest picture, RGBA; written with the loop's lock held
    int w, h, dead;
} c;

static int load(void) {
    static int state;            // 1 loaded, -1 not there
    if (state) return state > 0;
    state = -1;
    void *lib = dlopen("libpipewire-0.3.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return 0;
#define LOAD(name) *(void **)&pw.name = dlsym(lib, #name); if (!pw.name) return 0;
    PW_CALLS(LOAD)
    pw.pw_init(NULL, NULL);
    return (state = 1);
}

// ---------------------------------------------------------------------------------------------
// The stream. These run on PipeWire's thread, with its lock held.

static void on_state(void *d, enum pw_stream_state old, enum pw_stream_state now, const char *error) {
    (void)d; (void)old;
    if (rl_debug()) fprintf(stderr, "redeye: screen stream state %d%s%s\n", (int)now, error ? ": " : "", error ? error : "");
    if (now == PW_STREAM_STATE_ERROR || now == PW_STREAM_STATE_UNCONNECTED) c.dead = 1;
}
static void on_param(void *d, uint32_t id, const struct spa_pod *param) {
    (void)d;
    if (id != SPA_PARAM_Format || !param || spa_format_video_raw_parse(param, &c.format) < 0) return;
    // Plain memory, not a graphics card's.
    uint8_t space[256];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(space, sizeof space);
    const struct spa_pod *want[1] = { spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
        SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int((1 << SPA_DATA_MemPtr) | (1 << SPA_DATA_MemFd))) };
    pw.pw_stream_update_params(c.stream, want, 1);
}
static void on_process(void *d) {
    (void)d;
    struct pw_buffer *b;
    while ((b = pw.pw_stream_dequeue_buffer(c.stream))) {
        struct spa_data *p = &b->buffer->datas[0];
        int w = (int)c.format.size.width, h = (int)c.format.size.height;
        size_t stride = p->chunk->stride > 0 ? (size_t)p->chunk->stride : (size_t)w * 4, from = p->chunk->offset;
        // A buffer without a picture only says that the pointer moved.
        int good = p->data && p->chunk->size > 0 && !(p->chunk->flags & SPA_CHUNK_FLAG_CORRUPTED) && w > 0 && h > 0 &&
                   stride >= (size_t)w * 4 && from + stride * (size_t)(h - 1) + (size_t)w * 4 <= p->maxsize;
        if (good && (w != c.w || h != c.h || !c.px)) {
            free(c.px);
            c.px = malloc((size_t)w * (size_t)h * 4);
            c.w = c.px ? w : 0; c.h = c.px ? h : 0;
        }
        if (good && c.px) {
            int bgr = c.format.format == SPA_VIDEO_FORMAT_BGRx || c.format.format == SPA_VIDEO_FORMAT_BGRA;
            for (int y = 0; y < h; y++) {
                const uint8_t *s = (const uint8_t *)p->data + from + stride * (size_t)y;
                uint8_t *o = c.px + (size_t)y * (size_t)w * 4;
                for (int x = 0; x < w; x++, s += 4, o += 4) { o[0] = s[bgr ? 2 : 0]; o[1] = s[1]; o[2] = s[bgr ? 0 : 2]; o[3] = 255; }
            }
        }
        pw.pw_stream_queue_buffer(c.stream, b);
    }
}
static const struct pw_stream_events stream_events = { PW_VERSION_STREAM_EVENTS, .state_changed = on_state, .param_changed = on_param, .process = on_process };

static int stream_start(int fd) {
    c.loop = pw.pw_thread_loop_new("redeye", NULL);
    if (!c.loop) { close(fd); return 0; }
    c.ctx = pw.pw_context_new(pw.pw_thread_loop_get_loop(c.loop), NULL, 0);
    if (!c.ctx || pw.pw_thread_loop_start(c.loop) < 0) { close(fd); return 0; }
    pw.pw_thread_loop_lock(c.loop);
    int ok = 0;
    c.core = pw.pw_context_connect_fd(c.ctx, fd, NULL, 0);   // takes the descriptor
    if (c.core) c.stream = pw.pw_stream_new(c.core, "redeye", pw.pw_properties_new(PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY, "Capture", PW_KEY_MEDIA_ROLE, "Screen", NULL));
    if (c.stream) {
        pw.pw_stream_add_listener(c.stream, &c.hook, &stream_events, NULL);
        uint8_t space[1024];
        struct spa_pod_builder b = SPA_POD_BUILDER_INIT(space, sizeof space);
        const struct spa_pod *want[1] = { spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
            SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video), SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
            SPA_FORMAT_VIDEO_format, SPA_POD_CHOICE_ENUM_Id(5, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRA, SPA_VIDEO_FORMAT_RGBx, SPA_VIDEO_FORMAT_RGBA),
            SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(&SPA_RECTANGLE(1920, 1080), &SPA_RECTANGLE(1, 1), &SPA_RECTANGLE(16384, 16384)),
            SPA_FORMAT_VIDEO_framerate, SPA_POD_CHOICE_RANGE_Fraction(&SPA_FRACTION(30, 1), &SPA_FRACTION(0, 1), &SPA_FRACTION(120, 1))) };
        ok = pw.pw_stream_connect(c.stream, PW_DIRECTION_INPUT, c.got.node, PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS, want, 1) >= 0;
    }
    pw.pw_thread_loop_unlock(c.loop);
    return ok;
}

// ---------------------------------------------------------------------------------------------
// The portal

// The desktop's note that this person has already chosen a display: it saves asking every time.
static void token_path(char *out, size_t cap) {
    const char *state = getenv("XDG_STATE_HOME"), *home = getenv("HOME");
    if (state && *state) snprintf(out, cap, "%s/redeye/screencast", state);
    else snprintf(out, cap, "%s/.local/state/redeye/screencast", home ? home : "");
}
static void token_load(void) {
    char path[4096];
    token_path(path, sizeof path);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t n = fd < 0 ? 0 : read(fd, c.token, sizeof c.token - 1);
    if (fd >= 0) close(fd);
    c.token[n > 0 ? n : 0] = 0;
}
static void token_store(void) {
    char path[4096];
    token_path(path, sizeof path);
    if (!c.token[0]) { unlink(path); return; }
    int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, 0600);
    if (fd < 0) return;
    if (write(fd, c.token, strlen(c.token)) < 0) unlink(path);
    close(fd);
}

static int read_session(const char *key, sd_bus_message *m, void *ud) {
    (void)ud;
    const char *v = NULL;
    if (strcmp(key, "session_handle") != 0 || sd_bus_message_read(m, "v", "s", &v) < 0 || !v) return 0;
    snprintf(c.session, sizeof c.session, "%s", v);
    return 1;
}
static int read_start(const char *key, sd_bus_message *m, void *ud) {
    (void)ud;
    if (!strcmp(key, "restore_token")) {
        const char *v = NULL;
        if (sd_bus_message_read(m, "v", "s", &v) < 0 || !v) return 0;
        snprintf(c.token, sizeof c.token, "%s", v);
        return 1;
    }
    if (strcmp(key, "streams") != 0 || sd_bus_message_enter_container(m, 'v', "a(ua{sv})") <= 0) return 0;
    if (sd_bus_message_enter_container(m, 'a', "(ua{sv})") > 0) {
        while (sd_bus_message_enter_container(m, 'r', "ua{sv}") > 0) {
            Stream s = {0};
            sd_bus_message_read(m, "u", &s.node);
            if (sd_bus_message_enter_container(m, 'a', "{sv}") >= 0) {
                while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
                    const char *name = NULL;
                    sd_bus_message_read(m, "s", &name);
                    if (name && !strcmp(name, "position")) s.placed = sd_bus_message_read(m, "v", "(ii)", &s.x, &s.y) >= 0;
                    else if (name && !strcmp(name, "size")) sd_bus_message_read(m, "v", "(ii)", &s.w, &s.h);
                    else sd_bus_message_skip(m, "v");
                    sd_bus_message_exit_container(m);
                }
                sd_bus_message_exit_container(m);
            }
            sd_bus_message_exit_container(m);
            if (!c.got.node) c.got = s;
        }
        sd_bus_message_exit_container(m);
    }
    sd_bus_message_exit_container(m);
    return 1;
}
static int call(sd_bus *bus, const char *method, RlPortalReader read, int ms) {
    char token[64], session[64];
    rl_portal_token(token, sizeof token);
    sd_bus_message *m = NULL;
    int r = sd_bus_message_new_method_call(bus, &m, PORTAL, PORTAL_PATH, CAST, method);
    if (r >= 0 && !strcmp(method, "CreateSession")) {
        rl_portal_token(session, sizeof session);
        r = sd_bus_message_append(m, "a{sv}", 2, "handle_token", "s", token, "session_handle_token", "s", session);
    } else if (r >= 0 && !strcmp(method, "SelectSources")) {
        // One display, without the pointer, remembered until the person takes it back.
        r = sd_bus_message_append(m, "oa{sv}", c.session, c.token[0] ? 6 : 5, "handle_token", "s", token, "types", "u", 1, "multiple", "b", 0,
                                  "cursor_mode", "u", 1, "persist_mode", "u", 2, "restore_token", "s", c.token);
    } else if (r >= 0) r = sd_bus_message_append(m, "osa{sv}", c.session, "", 1, "handle_token", "s", token);
    r = r < 0 ? -1 : rl_portal_request(m, token, read, NULL, ms);
    sd_bus_message_unref(m);
    return r;
}
static void session_close(sd_bus *bus) {
    if (c.session[0]) sd_bus_call_method(bus, PORTAL, c.session, "org.freedesktop.portal.Session", "Close", NULL, NULL, "");
    c.session[0] = 0;
}

// Starts the stream of display `index`; the desktop asks the person the first time. NULL when it is
// running, else why not, in English.
const char *rl_cast_open(int index) {
    sd_bus *bus = getenv("REDEYE_NO_PORTAL") ? NULL : rl_desk_bus();
    uint32_t version = 0;
    if (!bus || sd_bus_get_property_trivial(bus, PORTAL, PORTAL_PATH, CAST, "version", NULL, 'u', &version) < 0 || version < 4)
        return "Scrolling capture needs a desktop that can share the screen (the ScreenCast portal)";
    if (!load()) return "Scrolling capture needs PipeWire (libpipewire-0.3) on this desktop";
    rl_cast_close();
    token_load();
    const RlOutput *o = &rl_out[index];
    // A remembered choice may be another display: then ask again, once.
    for (int again = 0; again < 2; again++) {
        int had = c.token[0] != 0;
        memset(&c.got, 0, sizeof c.got);
        int r = call(bus, "CreateSession", read_session, 10000);
        if (r == 0 && c.session[0]) r = call(bus, "SelectSources", NULL, 10000);
        c.token[0] = 0;          // good for one use; the answer brings the next one
        if (r == 0) r = call(bus, "Start", read_start, 180000);
        if (r != 0 || !c.got.node) {
            session_close(bus);
            if (r == 1) return "The screen was not shared, so there is nothing to scroll";
            return "The desktop did not share the screen";
        }
        token_store();
        if (rl_debug()) fprintf(stderr, "redeye: screen stream %u: %dx%d at %d,%d\n", c.got.node, c.got.w, c.got.h, c.got.x, c.got.y);
        if (rl_nout == 1 || (c.got.placed && c.got.x == o->lx && c.got.y == o->ly && llabs(c.got.w - o->lw) < 3 && llabs(c.got.h - o->lh) < 3)) break;
        session_close(bus);
        c.token[0] = 0;
        token_store();
        if (!had || again) return "Another display was shared than the one you picked";
    }
    sd_bus_message *reply = NULL;
    int fd = -1;
    if (sd_bus_call_method(bus, PORTAL, PORTAL_PATH, CAST, "OpenPipeWireRemote", NULL, &reply, "oa{sv}", c.session, 0) >= 0 &&
        sd_bus_message_read(reply, "h", &fd) >= 0) fd = fcntl(fd, F_DUPFD_CLOEXEC, 3);
    sd_bus_message_unref(reply);
    c.on = 1;
    int ok = fd >= 0 && stream_start(fd), have = 0;
    for (uint64_t end = rl_now() + 5000; ok && !have && rl_now() < end;) {
        rl_pump(20);
        pw.pw_thread_loop_lock(c.loop);
        have = c.px != NULL;
        ok = !c.dead;
        pw.pw_thread_loop_unlock(c.loop);
    }
    if (have) return NULL;
    rl_cast_close();
    return "The desktop shared the screen but sent no picture";
}
int rl_cast_on(void) { return c.on; }
// The latest picture of the display, to be freed. 0 ok, 3 when the sharing was ended.
int rl_cast_frame(uint8_t **px, int64_t *w, int64_t *h) {
    int rc = 3;
    pw.pw_thread_loop_lock(c.loop);
    if (!c.dead && c.px && (*px = malloc((size_t)c.w * (size_t)c.h * 4))) {
        memcpy(*px, c.px, (size_t)c.w * (size_t)c.h * 4);
        *w = c.w; *h = c.h;
        rc = 0;
    }
    pw.pw_thread_loop_unlock(c.loop);
    return rc;
}
void rl_cast_close(void) {
    if (c.loop) {
        pw.pw_thread_loop_stop(c.loop);
        if (c.stream) pw.pw_stream_destroy(c.stream);
        if (c.core) pw.pw_core_disconnect(c.core);
        if (c.ctx) pw.pw_context_destroy(c.ctx);
        pw.pw_thread_loop_destroy(c.loop);
    }
    free(c.px);
    if (c.session[0]) session_close(rl_desk_bus());
    memset(&c, 0, sizeof c);
}
