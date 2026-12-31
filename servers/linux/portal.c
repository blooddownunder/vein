// GNOME, KDE and others: the desktop's own portals give the screen, take the input and share the clipboard. The person at
// the desk allows it once, and the desktop then gives us a token for the next time.
//
// One thread talks D-Bus. The other is PipeWire's, and brings the pictures.
#define _GNU_SOURCE
#include "desk.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef HAVE_EI
#include <libei.h>
#endif
#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>
#include <systemd/sd-bus.h>

#include "cursor.h"
#include "plat.h"

#define DESKTOP "org.freedesktop.portal.Desktop"
#define PATH "/org/freedesktop/portal/desktop"
#define REMOTE "org.freedesktop.portal.RemoteDesktop"
#define CAST "org.freedesktop.portal.ScreenCast"
#define CLIPBOARD "org.freedesktop.portal.Clipboard"
#define BLOCK 64u
#define QUEUE 4096u
#define DONE_MAX 64u

typedef enum { STOPPED, OPEN, LOCKED } State;

static struct {
    // The bus thread's own.
    sd_bus *bus;
    State state;
    uint64_t retry_at;
    char session[256], waiting[256], token[256], token_path[512];
    bool answered, closed, clip_ok, casting, complained, gnome;
    uint32_t answer, node, devices;
    int32_t logical_w, logical_h;
    char inhibitor[256], mapping[128];
#ifdef HAVE_EI
    struct ei *ei;
    struct { struct ei_device *dev; bool ready; } to[4]; // by EI_*
    uint32_t emulating;
#endif
    bool held[256], button[5], fine, moved;
    int32_t x, y;
    Clip mine; // what the desktop's clipboard holds of the client's

    int wake;
    _Atomic bool on, lost, failed;
    // Guarded by `mu`: from other threads for the bus thread.
    pthread_mutex_t mu;
    WireEvent queue[QUEUE];
    uint32_t head, tail;
    bool let_go, has_clip;
    Clip clip;
    struct { uint32_t serial; bool ok; } done[DONE_MAX];
    uint32_t done_n;

    // The PipeWire thread's own.
    struct pw_thread_loop *loop;
    struct pw_context *ctx;
    struct pw_core *core;
    struct pw_stream *stream;
    uint8_t *px, *dirty;
    uint32_t w, h, start_w;
    bool shown;
    uint32_t cur[CURSOR_SIDE * CURSOR_SIDE], hot_x, hot_y;
    bool cur_in, cur_have;
    // The screen's size in pixels, for the bus thread.
    _Atomic uint32_t now_w, now_h, first_w;
} P = {.mu = PTHREAD_MUTEX_INITIALIZER};

static void wake(void) {
    uint64_t one = 1;
    if (write(P.wake, &one, sizeof one) < 0) {}
}

// ---------------------------------------------------------------------------
// Pictures, on PipeWire's thread

static void hide(void) {
    server_lock();
    server_screen(NULL, 0, 0, 0);
    server_cursor(NULL, 0, 0);
    server_unlock();
    free(P.px), free(P.dirty);
    P.px = P.dirty = NULL, P.w = P.h = 0, P.shown = P.cur_in = P.cur_have = false;
}

static void on_format(void *arg, uint32_t id, const struct spa_pod *pod) {
    (void)arg;
    struct spa_video_info_raw f = {0};
    if (id != SPA_PARAM_Format || !pod || spa_format_video_raw_parse(pod, &f) < 0) return;
    uint32_t w = f.size.width, h = f.size.height;
    if (w != P.w || h != P.h) {
        hide();
        if (!w || !h || w > SERVER_MAX_DIM || h > SERVER_MAX_DIM) return server_say("this screen has a size that does not work");
        P.w = w, P.h = h;
        P.px = calloc((size_t)w * h, 4);
        P.dirty = calloc((w + BLOCK - 1) / BLOCK, (h + BLOCK - 1) / BLOCK);
        if (!P.px || !P.dirty) abort();
        uint32_t none = 0;
        atomic_compare_exchange_strong(&P.first_w, &none, w);
        atomic_store(&P.now_w, w), atomic_store(&P.now_h, h);
        server_say("screen %ux%u", w, h);
    }
    uint8_t buf[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof buf);
    const uint32_t most = sizeof(struct spa_meta_cursor) + sizeof(struct spa_meta_bitmap) + 1024 * 1024 * 4;
    const struct spa_pod *p[] = {
        spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers, SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(4, 2, 8),
                                   SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int((1 << SPA_DATA_MemPtr) | (1 << SPA_DATA_MemFd))),
        spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta, SPA_PARAM_META_type, SPA_POD_Id(SPA_META_Header), SPA_PARAM_META_size, SPA_POD_Int(sizeof(struct spa_meta_header))),
        spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta, SPA_PARAM_META_type, SPA_POD_Id(SPA_META_Cursor), SPA_PARAM_META_size,
                                   SPA_POD_CHOICE_RANGE_Int(sizeof(struct spa_meta_cursor) + sizeof(struct spa_meta_bitmap) + 64 * 64 * 4, sizeof(struct spa_meta_cursor), most)),
    };
    pw_stream_update_params(P.stream, p, 3);
}

static void see_pointer(struct spa_buffer *b) {
    struct spa_meta *meta = spa_buffer_find_meta(b, SPA_META_Cursor);
    if (!meta || meta->size < sizeof(struct spa_meta_cursor)) return;
    const struct spa_meta_cursor *c = meta->data;
    bool in = c->id, fresh = in != P.cur_in;
    P.cur_in = in;
    if (in && c->bitmap_offset >= sizeof *c && c->bitmap_offset <= meta->size - sizeof(struct spa_meta_bitmap)) {
        const struct spa_meta_bitmap *m = SPA_PTROFF(c, c->bitmap_offset, struct spa_meta_bitmap);
        uint32_t w = m->size.width, h = m->size.height, left = meta->size - c->bitmap_offset;
        bool swap = m->format == SPA_VIDEO_FORMAT_RGBA;
        fresh = true;
        P.cur_have = false;
        if (w && h && w <= 1024 && h <= 1024 && m->stride >= (int32_t)(w * 4) && m->offset <= left && (uint64_t)(uint32_t)m->stride * (h - 1) + w * 4 <= left - m->offset &&
            (swap || m->format == SPA_VIDEO_FORMAT_BGRA)) {
            uint32_t *px = malloc((size_t)w * h * 4);
            if (!px) abort();
            for (uint32_t y = 0; y < h; y++) memcpy(px + (size_t)y * w, SPA_PTROFF(m, m->offset + (size_t)y * (uint32_t)m->stride, uint8_t), w * 4);
            for (size_t i = 0; swap && i < (size_t)w * h; i++) px[i] = (px[i] & 0xff00ff00) | (px[i] >> 16 & 0xff) | (px[i] & 0xff) << 16;
            P.hot_x = c->hotspot.x < 0 ? 0 : (uint32_t)c->hotspot.x, P.hot_y = c->hotspot.y < 0 ? 0 : (uint32_t)c->hotspot.y;
            cursor_fit(px, w, h, &P.hot_x, &P.hot_y, P.cur);
            free(px);
            P.cur_have = true;
        }
    }
    server_lock();
    if (fresh) server_cursor(P.cur_in && P.cur_have ? (const uint8_t *)P.cur : NULL, P.hot_x, P.hot_y);
    if (in) server_cursor_at(c->position.x, c->position.y);
    server_unlock();
}

static bool has_picture(const struct spa_buffer *b) {
    const struct spa_meta_header *h = spa_buffer_find_meta_data(b, SPA_META_Header, sizeof *h);
    const struct spa_data *d = &b->datas[0];
    if (!P.px || !b->n_datas || !d->data || (h && h->flags & SPA_META_HEADER_FLAG_CORRUPTED) || d->chunk->flags & SPA_CHUNK_FLAG_CORRUPTED) return false;
    if (!d->chunk->size || d->chunk->stride < (int32_t)(P.w * 4)) return false;
    return d->chunk->offset <= d->maxsize && (uint64_t)(uint32_t)d->chunk->stride * (P.h - 1) + P.w * 4 <= d->maxsize - d->chunk->offset;
}

// Desktops say little or nothing about what changed, so compare with the last picture. That needs no lock, as only this
// thread writes there.
static void take(const struct spa_buffer *b) {
    const struct spa_data *d = &b->datas[0];
    const uint8_t *from = SPA_PTROFF(d->data, d->chunk->offset, uint8_t);
    size_t in = (uint32_t)d->chunk->stride, own = (size_t)P.w * 4;
    uint32_t cols = (P.w + BLOCK - 1) / BLOCK, rows = (P.h + BLOCK - 1) / BLOCK;
    bool any = !P.shown;
    memset(P.dirty, !P.shown, (size_t)cols * rows);
    for (uint32_t r = 0; P.shown && r < rows; r++) {
        uint8_t *mark = P.dirty + (size_t)r * cols;
        uint32_t end = (r + 1) * BLOCK < P.h ? (r + 1) * BLOCK : P.h;
        for (uint32_t y = r * BLOCK; y < end; y++) {
            const uint8_t *s = from + y * in, *o = P.px + y * own;
            if (!memcmp(s, o, own)) continue;
            any = true;
            for (uint32_t c = 0; c < cols; c++) {
                size_t at = (size_t)c * BLOCK * 4, n = c + 1 < cols ? BLOCK * 4 : own - at;
                if (!mark[c]) mark[c] = memcmp(s + at, o + at, n) != 0;
            }
        }
    }
    if (!any) return;
    server_lock();
    server_idle();
    for (uint32_t r = 0; r < rows; r++) {
        const uint8_t *mark = P.dirty + (size_t)r * cols;
        uint32_t y0 = r * BLOCK, y1 = y0 + BLOCK < P.h ? y0 + BLOCK : P.h;
        for (uint32_t c = 0; c < cols; c++) {
            if (!mark[c]) continue;
            uint32_t x0 = c * BLOCK;
            while (c + 1 < cols && mark[c + 1]) c++;
            uint32_t x1 = (c + 1) * BLOCK < P.w ? (c + 1) * BLOCK : P.w;
            for (uint32_t y = y0; y < y1; y++) memcpy(P.px + y * own + x0 * 4, from + y * in + x0 * 4, (x1 - x0) * 4);
            if (P.shown) server_damage(x0, y0, x1 - x0, y1 - y0);
        }
    }
    if (!P.shown) server_screen(P.px, P.w, P.h, P.w * 4), server_damage(0, 0, P.w, P.h), P.shown = true;
    server_frame();
    server_unlock();
}

static void on_process(void *arg) {
    (void)arg;
    struct pw_buffer *b, *best = NULL;
    while ((b = pw_stream_dequeue_buffer(P.stream))) {
        see_pointer(b->buffer);
        if (!has_picture(b->buffer)) {
            pw_stream_queue_buffer(P.stream, b);
            continue;
        }
        if (best) pw_stream_queue_buffer(P.stream, best);
        best = b;
    }
    if (best) take(best->buffer), pw_stream_queue_buffer(P.stream, best);
}

static void on_state(void *arg, enum pw_stream_state old, enum pw_stream_state now, const char *error) {
    (void)arg;
    // A change of the screen's mode ends GNOME's stream without another word.
    if (old == PW_STREAM_STATE_STREAMING && now != old) atomic_store(&P.lost, true), wake();
    if (now == PW_STREAM_STATE_STREAMING) atomic_store(&P.lost, false);
    if (now == PW_STREAM_STATE_ERROR) {
        server_say("no picture: %s", error ? error : "PipeWire failed");
        if (old != PW_STREAM_STATE_STREAMING) atomic_store(&P.failed, true), wake();
    }
}

static const struct pw_stream_events stream_events = {.version = PW_VERSION_STREAM_EVENTS, .state_changed = on_state, .param_changed = on_format, .process = on_process};

// With the PipeWire loop locked. `fd` below 0 ends the pictures.
static void cast(int fd) {
    if (P.stream) pw_stream_destroy(P.stream), P.stream = NULL;
    if (P.core) pw_core_disconnect(P.core), P.core = NULL;
    atomic_store(&P.lost, false);
    atomic_store(&P.failed, false);
    hide();
    if (fd < 0) return;
    P.core = pw_context_connect_fd(P.ctx, fd, NULL, 0);
    if (P.core) P.stream = pw_stream_new(P.core, "vein-screen", pw_properties_new(PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY, "Capture", PW_KEY_MEDIA_ROLE, "Screen", NULL));
    static struct spa_hook hook;
    uint8_t buf[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof buf);
    const struct spa_pod *f = spa_pod_builder_add_object(
        &b, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat, SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video), SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
        SPA_FORMAT_VIDEO_format, SPA_POD_CHOICE_ENUM_Id(3, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRA), SPA_FORMAT_VIDEO_size,
        SPA_POD_CHOICE_RANGE_Rectangle(&SPA_RECTANGLE(1920, 1080), &SPA_RECTANGLE(1, 1), &SPA_RECTANGLE(SERVER_MAX_DIM, SERVER_MAX_DIM)), SPA_FORMAT_VIDEO_framerate,
        SPA_POD_CHOICE_RANGE_Fraction(&SPA_FRACTION(60, 1), &SPA_FRACTION(0, 1), &SPA_FRACTION(240, 1)));
    if (!P.stream) goto fail;
    spa_zero(hook);
    pw_stream_add_listener(P.stream, &hook, &stream_events, NULL);
    if (pw_stream_connect(P.stream, PW_DIRECTION_INPUT, P.node, PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS, &f, 1) >= 0) return;
fail:
    server_say("no picture: PipeWire does not answer");
    atomic_store(&P.failed, true);
    wake();
}

static void pictures(int fd) {
    // Release the old screen before re-opening access. A blocking loop
    // invocation without this lock can leave the bus thread holding it,
    // so the next client connects but never receives a picture.
    pw_thread_loop_lock(P.loop);
    cast(fd);
    pw_thread_loop_unlock(P.loop);
}

// ---------------------------------------------------------------------------
// The session, on the bus thread

static void keep_token(void) {
    int fd = open(P.token_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return;
    if (write(fd, P.token, strlen(P.token)) < 0) {}
    close(fd);
}

static void find_token(void) {
    int fd = open(P.token_path, O_RDONLY | O_CLOEXEC);
    ssize_t n = fd < 0 ? 0 : read(fd, P.token, sizeof P.token - 1);
    P.token[n > 0 ? n : 0] = 0;
    if (fd >= 0) close(fd);
}

static int read_streams(sd_bus_message *m) {
    int r = sd_bus_message_enter_container(m, 'v', "a(ua{sv})");
    if (r < 0 || (r = sd_bus_message_enter_container(m, 'a', "(ua{sv})")) < 0) return r;
    for (bool first = true; (r = sd_bus_message_enter_container(m, 'r', "ua{sv}")) > 0; first = false) {
        uint32_t node;
        if ((r = sd_bus_message_read(m, "u", &node)) < 0 || (r = sd_bus_message_enter_container(m, 'a', "{sv}")) < 0) return r;
        if (first) P.node = node, P.logical_w = P.logical_h = 0, P.mapping[0] = 0;
        while ((r = sd_bus_message_enter_container(m, 'e', "sv")) > 0) {
            const char *k;
            if ((r = sd_bus_message_read(m, "s", &k)) < 0) return r;
            const char *id = NULL;
            if (first && !strcmp(k, "size")) r = sd_bus_message_read(m, "v", "(ii)", &P.logical_w, &P.logical_h);
            else if (first && !strcmp(k, "mapping_id")) r = sd_bus_message_read(m, "v", "s", &id);
            else r = sd_bus_message_skip(m, "v");
            if (id) snprintf(P.mapping, sizeof P.mapping, "%s", id);
            if (r < 0 || (r = sd_bus_message_exit_container(m)) < 0) return r;
        }
        if (r < 0 || (r = sd_bus_message_exit_container(m)) < 0 || (r = sd_bus_message_exit_container(m)) < 0) return r;
    }
    return r < 0 || (r = sd_bus_message_exit_container(m)) < 0 ? r : sd_bus_message_exit_container(m);
}

static int on_response(sd_bus_message *m, void *arg, sd_bus_error *e) {
    (void)arg, (void)e;
    const char *path = sd_bus_message_get_path(m);
    if (!path || !*P.waiting || strcmp(path, P.waiting)) return 0;
    P.answered = true, P.answer = 2;
    uint32_t code;
    if (sd_bus_message_read(m, "u", &code) < 0 || sd_bus_message_enter_container(m, 'a', "{sv}") < 0) return 0;
    while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
        const char *k, *s;
        int r, b;
        if (sd_bus_message_read(m, "s", &k) < 0) return 0;
        if (!strcmp(k, "session_handle")) {
            if ((r = sd_bus_message_read(m, "v", "s", &s)) >= 0) snprintf(P.session, sizeof P.session, "%s", s);
        } else if (!strcmp(k, "restore_token")) {
            if ((r = sd_bus_message_read(m, "v", "s", &s)) >= 0) snprintf(P.token, sizeof P.token, "%s", s), keep_token();
        } else if (!strcmp(k, "devices")) r = sd_bus_message_read(m, "v", "u", &P.devices);
        else if (!strcmp(k, "clipboard_enabled")) {
            if ((r = sd_bus_message_read(m, "v", "b", &b)) >= 0) P.clip_ok = b;
        } else if (!strcmp(k, "streams")) r = read_streams(m);
        else r = sd_bus_message_skip(m, "v");
        if (r < 0 || sd_bus_message_exit_container(m) < 0) return 0;
    }
    P.answer = code;
    return 0;
}

static int on_closed(sd_bus_message *m, void *arg, sd_bus_error *e) {
    (void)arg, (void)e;
    const char *path = sd_bus_message_get_path(m);
    if (path && !strcmp(path, P.session)) P.closed = true;
    return 0;
}

// A new call with the options still open, so that the caller can add some. Returns NULL when that fails.
static sd_bus_message *call_new(const char *iface, const char *method, const char *parent, bool session, bool asks) {
    static uint32_t count;
    sd_bus_message *m = NULL;
    char token[32];
    snprintf(token, sizeof token, "vein%u", ++count);
    if (sd_bus_message_new_method_call(P.bus, &m, DESKTOP, PATH, iface, method) < 0) return NULL;
    if (session) sd_bus_message_append(m, "o", P.session);
    if (parent) sd_bus_message_append(m, "s", parent);
    sd_bus_message_open_container(m, 'a', "{sv}");
    if (asks) sd_bus_message_append(m, "{sv}", "handle_token", "s", token);
    return m;
}

// Sends it and waits for what the desktop, or the person, answers. 0 is yes, 1 is no, anything else a failure.
static uint32_t ask(sd_bus_message *m, char *why, size_t why_len) {
    sd_bus_error e = SD_BUS_ERROR_NULL;
    sd_bus_message *back = NULL;
    const char *path;
    uint32_t answer = 2;
    snprintf(why, why_len, "no answer");
    if (!m || sd_bus_message_close_container(m) < 0) goto out;
    int r = sd_bus_call(P.bus, m, 0, &e, &back);
    if (r < 0 || sd_bus_message_read(back, "o", &path) < 0) {
        snprintf(why, why_len, "%s", e.message ? e.message : strerror(-r));
        goto out;
    }
    snprintf(P.waiting, sizeof P.waiting, "%s", path);
    P.answered = false;
    while (!P.answered && !P.closed) {
        if ((r = sd_bus_process(P.bus, NULL)) < 0) {
            server_say("the desktop closed the connection");
            exit(1);
        }
        if (!r) sd_bus_wait(P.bus, UINT64_MAX);
    }
    answer = P.closed ? 1 : P.answer;
    snprintf(why, why_len, answer == 1 ? "it was not allowed" : "the desktop refused");
out:
    P.waiting[0] = 0;
    sd_bus_error_free(&e);
    sd_bus_message_unref(back);
    sd_bus_message_unref(m);
    return answer;
}

// Sends it without waiting. Takes `m`.
static void tell(sd_bus_message *m) {
    if (!m) return;
    sd_bus_message_set_expect_reply(m, 0);
    sd_bus_send(P.bus, m, NULL);
    sd_bus_message_unref(m);
}

// For input: waits until the portal has passed it on. It works on several calls at once, so that a key could go up before it
// went down.
static void tell_in_order(sd_bus_message *m) {
    if (!m) return;
    sd_bus_error e = SD_BUS_ERROR_NULL;
    if (sd_bus_call(P.bus, m, 1000000, &e, NULL) < 0 && !P.complained) P.complained = true, server_say("the desktop refused input: %s", e.message ? e.message : "no answer");
    sd_bus_error_free(&e);
    sd_bus_message_unref(m);
}

static bool screen_locked(void) {
    static const char *const at[][3] = {{"org.gnome.ScreenSaver", "/org/gnome/ScreenSaver", "org.gnome.ScreenSaver"}, {"org.freedesktop.ScreenSaver", "/org/freedesktop/ScreenSaver", "org.freedesktop.ScreenSaver"}};
    int is = 0;
    for (int i = 0; i < 2 && !is; i++) {
        sd_bus_message *m = NULL;
        if (sd_bus_call_method(P.bus, at[i][0], at[i][1], at[i][2], "GetActive", NULL, &m, NULL) >= 0) sd_bus_message_read(m, "b", &is);
        sd_bus_message_unref(m);
    }
    return is;
}

#ifdef HAVE_EI
// Input over a socket straight to the compositor. It keeps the order and knows where each screen is.
enum { EI_KEYS, EI_POINT, EI_BUTTONS, EI_WHEEL };
static const enum ei_device_capability ei_caps[] = {EI_DEVICE_CAP_KEYBOARD, EI_DEVICE_CAP_POINTER_ABSOLUTE, EI_DEVICE_CAP_BUTTON, EI_DEVICE_CAP_SCROLL};

static void ei_shut(void) {
    for (int i = 0; i < 4; i++) {
        if (P.to[i].dev) ei_device_unref(P.to[i].dev);
        P.to[i].dev = NULL, P.to[i].ready = false;
    }
    if (P.ei) ei_unref(P.ei), P.ei = NULL;
}

static void ei_read(void) {
    if (!P.ei) return;
    ei_dispatch(P.ei);
    bool ended = false;
    for (struct ei_event *e; (e = ei_get_event(P.ei)); ei_event_unref(e)) {
        struct ei_device *d = ei_event_get_device(e);
        switch (ei_event_get_type(e)) {
        case EI_EVENT_SEAT_ADDED: ei_seat_bind_capabilities(ei_event_get_seat(e), EI_DEVICE_CAP_KEYBOARD, EI_DEVICE_CAP_POINTER_ABSOLUTE, EI_DEVICE_CAP_BUTTON, EI_DEVICE_CAP_SCROLL, NULL); break;
        case EI_EVENT_DEVICE_ADDED:
            for (int i = 0; i < 4; i++) {
                // One device can point, click and scroll. Prefer that one, so that these stay in order.
                if (!ei_device_has_capability(d, ei_caps[i]) || (P.to[i].dev && !ei_device_has_capability(d, EI_DEVICE_CAP_POINTER_ABSOLUTE))) continue;
                if (P.to[i].dev) ei_device_unref(P.to[i].dev);
                P.to[i].dev = ei_device_ref(d), P.to[i].ready = false;
            }
            break;
        case EI_EVENT_DEVICE_RESUMED:
            ei_device_start_emulating(d, ++P.emulating);
            for (int i = 0; i < 4; i++)
                if (P.to[i].dev == d) P.to[i].ready = true;
            break;
        case EI_EVENT_DEVICE_PAUSED:
            for (int i = 0; i < 4; i++)
                if (P.to[i].dev == d) P.to[i].ready = false;
            break;
        case EI_EVENT_DEVICE_REMOVED:
            for (int i = 0; i < 4; i++)
                if (P.to[i].dev == d) ei_device_unref(d), P.to[i].dev = NULL, P.to[i].ready = false;
            break;
        case EI_EVENT_DISCONNECT: ended = true; break;
        default: break;
        }
    }
    if (ended) ei_shut();
}

static struct ei_device *ei_to(int i) { return P.to[i].ready ? P.to[i].dev : NULL; }

// `x` and `y` are parts of the screen, from 0 to 1.
static bool ei_point(double x, double y) {
    struct ei_device *d = ei_to(EI_POINT);
    struct ei_region *g = NULL, *r;
    if (!d) return false;
    for (size_t i = 0; (r = ei_device_get_region(d, i)); i++) {
        const char *id = ei_region_get_mapping_id(r);
        if (!g || (id && *P.mapping && !strcmp(id, P.mapping))) g = r;
    }
    if (!g) return false;
    ei_device_pointer_motion_absolute(d, ei_region_get_x(g) + x * ei_region_get_width(g), ei_region_get_y(g) + y * ei_region_get_height(g));
    ei_device_frame(d, ei_now(P.ei));
    return true;
}
#endif

static void shut(void) {
#ifdef HAVE_EI
    ei_shut();
#endif
    if (P.casting) pictures(-1), P.casting = false;
    atomic_store(&P.first_w, 0);
    atomic_store(&P.now_w, 0);
    free(P.mine.data);
    P.mine = (Clip){0};
    if (*P.session && !P.closed) sd_bus_call_method(P.bus, DESKTOP, P.session, "org.freedesktop.portal.Session", "Close", NULL, NULL, NULL);
    P.session[0] = 0, P.closed = P.clip_ok = P.moved = P.fine = false;
    memset(P.held, 0, sizeof P.held), memset(P.button, 0, sizeof P.button);
}

static void open_session(void) {
    // A delayed Closed signal from the previous session must not stop a
    // freshly restored display with the same session path.
    static uint32_t count;
    char handle[32];
    snprintf(handle, sizeof handle, "vein%u", ++count);
    if (P.state != OPEN) portal_status("waiting-permission");
    char why[256];
    uint32_t no;
    P.closed = P.complained = false;
    sd_bus_message *m = call_new(REMOTE, "CreateSession", NULL, false, true);
    if (m) sd_bus_message_append(m, "{sv}", "session_handle_token", "s", handle);
    if ((no = ask(m, why, sizeof why))) goto fail;
    m = call_new(REMOTE, "SelectDevices", NULL, true, true);
    if (m) sd_bus_message_append(m, "{sv}{sv}", "types", "u", 3u, "persist_mode", "u", 2u);
    if (m && *P.token) sd_bus_message_append(m, "{sv}", "restore_token", "s", P.token);
    if ((no = ask(m, why, sizeof why))) goto fail;
    m = call_new(CAST, "SelectSources", NULL, true, true);
    // A whole screen, with the pointer beside the picture instead of in it.
    if (m) sd_bus_message_append(m, "{sv}{sv}{sv}", "types", "u", 1u, "multiple", "b", 0, "cursor_mode", "u", 4u);
    if ((no = ask(m, why, sizeof why))) goto fail;
    m = call_new(CLIPBOARD, "RequestClipboard", NULL, true, false);
    if (m) {
        sd_bus_message_close_container(m);
        sd_bus_call(P.bus, m, 0, NULL, NULL);
        sd_bus_message_unref(m);
    }
    if (!*P.token) server_say("waiting for the person at this desktop to allow sharing, with remote interaction switched on");
    P.node = 0, P.devices = 0;
    if ((no = ask(call_new(REMOTE, "Start", "", true, true), why, sizeof why))) goto fail;
    if (!P.node) {
        snprintf(why, sizeof why, "the desktop gave no screen");
        goto fail;
    }
    if ((P.devices & 3) != 3) server_say("the desktop does not allow %s", P.devices & 1 ? "the mouse" : P.devices & 2 ? "the keyboard" : "the mouse and keyboard");
    if (!P.clip_ok) server_say("this desktop does not share its clipboard");
    P.state = OPEN;
    portal_status((P.devices & 3) == 3 ? "ready" : "limited-input");
#ifdef HAVE_EI
    sd_bus_message *back = NULL;
    int fd = -1;
    m = call_new(REMOTE, "ConnectToEIS", NULL, true, false);
    if (m && sd_bus_message_close_container(m) >= 0 && sd_bus_call(P.bus, m, 0, NULL, &back) >= 0 && sd_bus_message_read(back, "h", &fd) >= 0 && (fd = fcntl(fd, F_DUPFD_CLOEXEC, 3)) >= 0) {
        P.ei = ei_new_sender(NULL);
        if (!P.ei) close(fd);
        else {
            ei_configure_name(P.ei, "Vein");
            if (ei_setup_backend_fd(P.ei, fd)) ei_shut();
        }
    }
    sd_bus_message_unref(back);
    sd_bus_message_unref(m);
#endif
    server_say("this desktop can be shared now");
    return;
fail:
    shut();
    if (screen_locked()) {
        P.state = LOCKED, P.retry_at = now_us() + 2000000;
        portal_status("locked");
        return;
    }
    // After a refusal only the person at the desk should trigger a new prompt.
    if (no == 1) P.token[0] = 0, unlink(P.token_path);
    server_say("this desktop is not shared: %s", why);
    P.state = STOPPED, P.retry_at = UINT64_MAX;
    portal_status(no == 1 ? "permission-denied" : "portal-unavailable");
}

// Keeps the screen on while somebody watches.
static void stay_awake(bool on) {
    if (on) {
        sd_bus_message *back = NULL;
        const char *path;
        P.inhibitor[0] = 0;
        if (sd_bus_call_method(P.bus, DESKTOP, PATH, "org.freedesktop.portal.Inhibit", "Inhibit", NULL, &back, "sua{sv}", "", 8u, 1, "reason", "s", "Somebody uses this desktop with Vein") >= 0 &&
            sd_bus_message_read(back, "o", &path) >= 0)
            snprintf(P.inhibitor, sizeof P.inhibitor, "%s", path);
        sd_bus_message_unref(back);
    } else if (*P.inhibitor) {
        sd_bus_call_method(P.bus, DESKTOP, P.inhibitor, "org.freedesktop.portal.Request", "Close", NULL, NULL, NULL);
        P.inhibitor[0] = 0;
    }
}

static void open_pictures(void) {
    sd_bus_error e = SD_BUS_ERROR_NULL;
    sd_bus_message *back = NULL, *m = call_new(CAST, "OpenPipeWireRemote", NULL, true, false);
    int fd = -1;
    P.casting = true;
    if (m && sd_bus_message_close_container(m) >= 0 && sd_bus_call(P.bus, m, 0, &e, &back) >= 0 && sd_bus_message_read(back, "h", &fd) >= 0) fd = fcntl(fd, F_DUPFD_CLOEXEC, 3);
    if (fd >= 0) pictures(fd);
    else {
        server_say("no picture: %s", e.message ? e.message : "the desktop gave none");
        atomic_store(&P.failed, true);
    }
    sd_bus_error_free(&e);
    sd_bus_message_unref(back);
    sd_bus_message_unref(m);
}

// ---------------------------------------------------------------------------
// Input

static void press(uint16_t c, bool down) {
    if (P.held[c] == down) return;
    P.held[c] = down;
#ifdef HAVE_EI
    if (P.ei) {
        struct ei_device *d = ei_to(EI_KEYS);
        if (d) ei_device_keyboard_key(d, c, down), ei_device_frame(d, ei_now(P.ei));
        return;
    }
#endif
    sd_bus_message *m = call_new(REMOTE, "NotifyKeyboardKeycode", NULL, true, false);
    if (m) sd_bus_message_close_container(m), sd_bus_message_append(m, "iu", (int32_t)c, (uint32_t)down);
    tell_in_order(m);
}

static void point(void) {
    P.moved = false;
    uint32_t w = atomic_load(&P.now_w), h = atomic_load(&P.now_h), first = atomic_load(&P.first_w);
    if (!w) return;
    // Some desktops round, others cut off. A quarter in is the right pixel for both.
    double px = P.x * (w - 1.0) / 32767 + 0.25, py = P.y * (h - 1.0) / 32767 + 0.25;
#ifdef HAVE_EI
    if (P.ei) return (void)ei_point(px / w, py / h);
#endif
    // The desktop counts in its own units, of which one can be several pixels. It told how many there were at the start.
    // GNOME counts pixels, whatever the specification says.
    double k = P.logical_w > 0 && first && !P.gnome ? (double)P.logical_w / first : 1;
    sd_bus_message *m = call_new(REMOTE, "NotifyPointerMotionAbsolute", NULL, true, false);
    if (m) sd_bus_message_close_container(m), sd_bus_message_append(m, "udd", P.node, px * k, py * k);
    tell_in_order(m);
}

static void button(int b, bool down) {
    if (P.button[b] == down) return;
    P.button[b] = down;
    if (P.moved) point();
#ifdef HAVE_EI
    if (P.ei) {
        struct ei_device *d = ei_to(EI_BUTTONS);
        if (d) ei_device_button_button(d, 0x110u + (uint32_t)b, down), ei_device_frame(d, ei_now(P.ei));
        return;
    }
#endif
    sd_bus_message *m = call_new(REMOTE, "NotifyPointerButton", NULL, true, false);
    if (m) sd_bus_message_close_container(m), sd_bus_message_append(m, "iu", 0x110 + b, (uint32_t)down);
    tell_in_order(m);
}

// 120 is one notch. A part of one comes from a trackpad. Down and right are positive.
static void wheel(uint32_t axis, int32_t v) {
    if (P.moved) point();
    bool notch = !(v % 120);
#ifdef HAVE_EI
    if (P.ei) {
        struct ei_device *d = ei_to(EI_WHEEL);
        if (!d) return;
        if (notch) ei_device_scroll_discrete(d, axis ? v : 0, axis ? 0 : v);
        double part = v / (P.gnome ? 12.0 : 8.0); // GNOME has 10 units in a notch, others 15
        if (!notch) ei_device_scroll_delta(d, axis ? part : 0, axis ? 0 : part);
        return ei_device_frame(d, ei_now(P.ei));
    }
#endif
    sd_bus_message *m = call_new(REMOTE, notch ? "NotifyPointerAxisDiscrete" : "NotifyPointerAxis", NULL, true, false);
    if (m) {
        sd_bus_message_close_container(m);
        if (notch) sd_bus_message_append(m, "ui", axis, v / 120);
        else sd_bus_message_append(m, "dd", axis ? v / 8.0 : 0.0, axis ? 0.0 : v / 8.0);
    }
    tell_in_order(m);
}

static void feed(const WireEvent *e) {
    enum { WHEEL = 8, HWHEEL = 6, WHEEL_FINE = 11, HWHEEL_FINE = 12 };
    if ((e->dev == DEV_KEYBOARD && !(P.devices & 1)) || (e->dev == DEV_TABLET && !(P.devices & 2))) return;
    if (e->type == 0) {
        if (P.moved) point();
    } else if (e->type == 1 && (e->value == 0 || e->value == 1)) {
        if (e->dev == DEV_KEYBOARD && e->code >= 1 && e->code < 249) press(e->code, e->value);
        else if (e->dev == DEV_TABLET && e->code >= 0x110 && e->code <= 0x114) button(e->code - 0x110, e->value);
    } else if (e->type == 3 && e->dev == DEV_TABLET && e->code < 2 && e->value >= 0 && e->value <= 32767) {
        *(e->code ? &P.y : &P.x) = e->value;
        P.moved = true;
    } else if (e->type == 2 && e->dev == DEV_TABLET && e->value > -100000 && e->value < 100000) {
        // Clients that send fine steps send whole notches too.
        if (e->code == WHEEL_FINE || e->code == HWHEEL_FINE) P.fine = true;
        if (e->code == WHEEL_FINE) wheel(0, -e->value);
        if (e->code == HWHEEL_FINE) wheel(1, e->value);
        if (e->code == WHEEL && !P.fine) wheel(0, -e->value * 120);
        if (e->code == HWHEEL && !P.fine) wheel(1, e->value * 120);
    }
}

static void portal_input(const WireEvent *e) {
    pthread_mutex_lock(&P.mu);
    if (P.tail - P.head < QUEUE) P.queue[P.tail++ % QUEUE] = *e;
    else if (e->type == 1 && !e->value) P.head = P.tail, P.let_go = true;
    pthread_mutex_unlock(&P.mu);
    if (!e->type) wake();
}

static void portal_release(void) {
    pthread_mutex_lock(&P.mu);
    // Drop pending input from the previous controller. Its keys must come
    // up before processing the first key from the new controller.
    P.head = P.tail;
    if (P.has_clip) free(P.clip.data), P.has_clip = false;
    P.let_go = true;
    pthread_mutex_unlock(&P.mu);
    wake();
}

// ---------------------------------------------------------------------------
// Clipboard

static void written(uint32_t serial, bool ok) {
    pthread_mutex_lock(&P.mu);
    if (P.done_n < DONE_MAX) P.done[P.done_n].serial = serial, P.done[P.done_n++].ok = ok;
    pthread_mutex_unlock(&P.mu);
    wake();
}

// Something was copied. It names the kinds it can come as.
static int on_owner(sd_bus_message *m, void *arg, sd_bus_error *err) {
    (void)arg, (void)err;
    static const char *const text[] = {"text/plain;charset=utf-8", "UTF8_STRING", "text/plain"};
    const char *session, *k, *s;
    int ours = 0, best = 9;
    bool png = false, keep = false;
    uint32_t controller = server_clip_session();
    if (sd_bus_message_read(m, "o", &session) < 0 || strcmp(session, P.session) || !controller || !P.clip_ok) return 0;
    if (sd_bus_message_enter_container(m, 'a', "{sv}") < 0) return 0;
    while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
        if (sd_bus_message_read(m, "s", &k) < 0) return 0;
        if (!strcmp(k, "session_is_owner")) {
            if (sd_bus_message_read(m, "v", "b", &ours) < 0) return 0;
        } else if (!strcmp(k, "mime_types")) {
            const char *type;
            bool wrapped;
            // The specification says "as". GNOME puts it into a structure.
            if (sd_bus_message_peek_type(m, NULL, &type) < 0 || sd_bus_message_enter_container(m, 'v', type) < 0) return 0;
            wrapped = *type == '(';
            if ((wrapped && sd_bus_message_enter_container(m, 'r', "as") < 0) || sd_bus_message_enter_container(m, 'a', "s") < 0) return 0;
            while (sd_bus_message_read(m, "s", &s) > 0) {
                for (int i = 0; i < 3; i++)
                    if (!strcmp(s, text[i]) && i < best) best = i;
                if (!strcmp(s, "image/png")) png = true;
                // Password managers mark what must not leave this program.
                if (!strcmp(s, OURS) || !strcmp(s, "x-kde-passwordManagerHint")) keep = true;
            }
            if (sd_bus_message_exit_container(m) < 0 || (wrapped && sd_bus_message_exit_container(m) < 0) || sd_bus_message_exit_container(m) < 0) return 0;
        } else if (sd_bus_message_skip(m, "v") < 0) return 0;
        if (sd_bus_message_exit_container(m) < 0) return 0;
    }
    if (ours || keep || (best > 2 && !png)) return 0;
    sd_bus_message *back = NULL;
    int fd;
    if (sd_bus_call_method(P.bus, DESKTOP, PATH, CLIPBOARD, "SelectionRead", NULL, &back, "os", P.session, best < 3 ? text[best] : "image/png") >= 0 && sd_bus_message_read(back, "h", &fd) >= 0 &&
        (fd = fcntl(fd, F_DUPFD_CLOEXEC, 3)) >= 0)
        pipe_read(fd, best < 3 ? CLIP_TEXT : CLIP_PNG, controller);
    sd_bus_message_unref(back);
    return 0;
}

// A program pastes what the client copied.
static int on_transfer(sd_bus_message *m, void *arg, sd_bus_error *err) {
    (void)arg, (void)err;
    const char *session, *type;
    uint32_t serial;
    if (sd_bus_message_read(m, "osu", &session, &type, &serial) < 0 || strcmp(session, P.session)) return 0;
    sd_bus_message *back = NULL;
    int fd;
    if (P.mine.data && strcmp(type, OURS) && sd_bus_call_method(P.bus, DESKTOP, PATH, CLIPBOARD, "SelectionWrite", NULL, &back, "ou", P.session, serial) >= 0 && sd_bus_message_read(back, "h", &fd) >= 0 &&
        (fd = fcntl(fd, F_DUPFD_CLOEXEC, 3)) >= 0)
        pipe_write(fd, P.mine.data, P.mine.len, written, serial);
    else written(serial, false);
    sd_bus_message_unref(back);
    return 0;
}

static void put_clip(Clip c) {
    if (!P.clip_ok || P.state != OPEN) return free(c.data);
    free(P.mine.data);
    P.mine = c;
    sd_bus_message *m = call_new(CLIPBOARD, "SetSelection", NULL, true, false);
    if (!m) return;
    sd_bus_message_open_container(m, 'e', "sv");
    sd_bus_message_append(m, "s", "mime_types");
    sd_bus_message_open_container(m, 'v', "as");
    if (c.kind == CLIP_PNG) sd_bus_message_append(m, "as", 2, "image/png", OURS);
    else sd_bus_message_append(m, "as", 6, "text/plain;charset=utf-8", "text/plain", "UTF8_STRING", "STRING", "TEXT", OURS);
    sd_bus_message_close_container(m);
    sd_bus_message_close_container(m);
    sd_bus_message_close_container(m);
    tell(m);
}

static void portal_clip(uint32_t kind, uint8_t *data, uint32_t len) {
    pthread_mutex_lock(&P.mu);
    if (P.has_clip) free(P.clip.data);
    P.clip = (Clip){kind, len, data}, P.has_clip = true;
    pthread_mutex_unlock(&P.mu);
    wake();
}

// ---------------------------------------------------------------------------

// What other threads left for this one.
static void collect(void) {
    for (;;) {
        WireEvent e = {0};
        pthread_mutex_lock(&P.mu);
        bool let_go = P.let_go;
        P.let_go = false;
        bool some = P.head != P.tail;
        if (some) e = P.queue[P.head++ % QUEUE];
        pthread_mutex_unlock(&P.mu);
        if (let_go) {
            P.moved = P.fine = false;
            for (uint16_t k = 0; k < 256; k++)
                if (P.held[k]) press(k, false);
            for (int b = 0; b < 5; b++)
                if (P.button[b]) button(b, false);
        }
        if (!some) break;
        if (P.state == OPEN) feed(&e);
    }
    pthread_mutex_lock(&P.mu);
    bool has = P.has_clip;
    Clip c = P.clip;
    typeof(P.done[0]) done[DONE_MAX];
    uint32_t n = P.done_n;
    memcpy(done, P.done, n * sizeof *done);
    P.has_clip = false, P.done_n = 0;
    pthread_mutex_unlock(&P.mu);
    if (has) put_clip(c);
    for (uint32_t i = 0; i < n && P.state == OPEN; i++) {
        sd_bus_message *m = NULL;
        if (sd_bus_message_new_method_call(P.bus, &m, DESKTOP, PATH, CLIPBOARD, "SelectionWriteDone") >= 0) sd_bus_message_append(m, "oub", P.session, done[i].serial, (int)done[i].ok);
        tell(m);
    }
}

static void *run(void *arg) {
    (void)arg;
    plat_exact();
    bool was = false;
    uint64_t lost_at = 0;
    open_session();
    for (;;) {
        uint64_t now = now_us(), next = UINT64_MAX;
        bool on = atomic_load(&P.on);
        if (on != was) {
            was = on;
            stay_awake(on);
            if (!on && P.casting) pictures(-1), P.casting = false;
        }
        if (P.closed) {
            // The desktop does this when it locks. Else the person at the desk pressed stop, and that must hold.
            portal_status("stopped");
            shut();
            usleep(1000000);
            bool locked = screen_locked();
            P.state = locked ? LOCKED : STOPPED, P.retry_at = locked ? now_us() + 2000000 : UINT64_MAX;
            if (locked) portal_status("locked");
            else P.token[0] = 0, unlink(P.token_path);
            server_say(locked ? "this desktop is locked, and shows nothing until it is unlocked" : "sharing was stopped at the desktop. Start vein-server again to share");
        }
        if (P.state == LOCKED && now >= P.retry_at) {
            if (screen_locked()) P.retry_at = now + 2000000;
            else open_session();
        }
        if (P.state == OPEN && on && !P.casting) open_pictures();
        if (P.state == OPEN && P.casting && atomic_load(&P.failed)) {
            portal_status("portal-unavailable");
            shut();
            P.state = STOPPED;
            continue;
        }
        if (P.state == OPEN && P.casting && atomic_load(&P.lost)) {
            // Give the desktop time to finish, or to go on by itself.
            if (!lost_at) lost_at = now;
            if (now - lost_at >= 700000) {
                lost_at = 0, atomic_store(&P.lost, false);
                // The portal may prompt again, even with a restore token.
                // Suspend media, input, clipboard and new connections first.
                portal_status(*P.token ? "restoring" : "stopped");
                shut();
                if (*P.token) open_session();
                else {
                    P.state = STOPPED;
                    server_say("the desktop ended the picture");
                }
                continue;
            }
        } else lost_at = 0;
#ifdef HAVE_EI
        ei_read();
#endif
        collect();
        int r = sd_bus_process(P.bus, NULL);
        if (r < 0) {
            // The desktop ended. The service starts this program again with the next one.
            server_say("the desktop closed the connection");
            exit(1);
        }
        if (r > 0) continue;
        if (P.state == LOCKED) next = P.retry_at;
        if (lost_at) next = lost_at + 700000;
        uint64_t bus;
        if (sd_bus_get_timeout(P.bus, &bus) >= 0 && bus < next) next = bus;
        now = now_us();
        uint64_t left = next == UINT64_MAX ? 60000000 : next > now ? next - now : 0;
        struct timespec ts = {(time_t)(left / 1000000), (long)(left % 1000000) * 1000};
        struct pollfd p[3] = {{sd_bus_get_fd(P.bus), (short)sd_bus_get_events(P.bus), 0}, {P.wake, POLLIN, 0}, {-1, POLLIN, 0}};
#ifdef HAVE_EI
        if (P.ei) p[2].fd = ei_get_fd(P.ei);
#endif
        ppoll(p, 3, &ts, NULL);
        uint64_t n;
        if (p[1].revents && read(P.wake, &n, sizeof n) < 0) {}
    }
    return NULL;
}

static bool portal_start(const char *output, char *why, size_t why_len) {
    uint32_t types = 0, modes = 0;
    if (sd_bus_open_user(&P.bus) < 0) return snprintf(why, why_len, "no session bus"), false;
    // So that the desktop's question names Vein. It works once `install` or a package put the .desktop file in place, and
    // only as the first thing that this connection asks.
    sd_bus_call_method(P.bus, DESKTOP, PATH, "org.freedesktop.host.portal.Registry", "Register", NULL, NULL, "sa{sv}", APP_ID, 0);
    sd_bus_get_property_trivial(P.bus, DESKTOP, PATH, REMOTE, "AvailableDeviceTypes", NULL, 'u', &types);
    sd_bus_get_property_trivial(P.bus, DESKTOP, PATH, CAST, "AvailableCursorModes", NULL, 'u', &modes);
    if ((types & 3) != 3 || !(modes & 4)) {
        snprintf(why, why_len, "its portal has no %s", (types & 3) != 3 ? "RemoteDesktop" : "screen sharing with a separate pointer");
        P.bus = sd_bus_flush_close_unref(P.bus);
        return false;
    }
    sd_bus_message *m = NULL;
    int is = 0;
    if (sd_bus_call_method(P.bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameHasOwner", NULL, &m, "s", "org.gnome.Mutter.RemoteDesktop") >= 0) sd_bus_message_read(m, "b", &is);
    sd_bus_message_unref(m);
    P.gnome = is;
    if (output) server_say("--output does nothing here: the desktop asks which screen to share");
    if (!config_path(P.token_path, sizeof P.token_path, "vein/desktop-token")) return snprintf(why, why_len, "no home folder"), false;
    find_token();
    sd_bus_match_signal(P.bus, NULL, DESKTOP, NULL, "org.freedesktop.portal.Request", "Response", on_response, NULL);
    sd_bus_match_signal(P.bus, NULL, DESKTOP, NULL, "org.freedesktop.portal.Session", "Closed", on_closed, NULL);
    sd_bus_match_signal(P.bus, NULL, DESKTOP, PATH, CLIPBOARD, "SelectionOwnerChanged", on_owner, NULL);
    sd_bus_match_signal(P.bus, NULL, DESKTOP, PATH, CLIPBOARD, "SelectionTransfer", on_transfer, NULL);
    P.wake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    pw_init(NULL, NULL);
    P.loop = pw_thread_loop_new("vein-screen", NULL);
    if (P.loop) P.ctx = pw_context_new(pw_thread_loop_get_loop(P.loop), NULL, 0);
    if (!P.ctx || pw_thread_loop_start(P.loop)) return snprintf(why, why_len, "PipeWire does not run"), false;
    pthread_t t;
    return !pthread_create(&t, NULL, run, NULL);
}

static void portal_connected(bool on) {
    atomic_store(&P.on, on);
    wake();
}

static void portal_taken(void) {}

const Desk desk_portal = {"portal", portal_start, portal_input, portal_release, portal_clip, portal_connected, portal_taken};
