// Takes the screen, and gives input and the clipboard, with Wayland protocols that need no root and ask nothing.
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
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#include "cursor.h"
#include "plat.h"
#include "ext-data-control-v1.h"
#include "ext-image-capture-source-v1.h"
#include "ext-image-copy-capture-v1.h"
#include "virtual-keyboard-unstable-v1.h"
#include "wlr-screencopy-unstable-v1.h"
#include "wlr-virtual-pointer-unstable-v1.h"

#define MAX_OUTPUTS 16
#define MAX_RECTS 256

typedef struct ext_image_copy_capture_session_v1 Capture;
typedef struct ext_image_copy_capture_frame_v1 Frame;
typedef struct zwlr_screencopy_frame_v1 Copy;

typedef struct {
    struct wl_output *out;
    uint32_t id;
    char name[64];
} Output;

typedef struct {
    struct { int32_t x, y, w, h; } r[MAX_RECTS];
    uint32_t n;
    bool all;
} Damage;

typedef struct {
    struct wl_buffer *buf;
    uint8_t *px;
    size_t len;
} Shm;

// One capture: of the screen, or of the pointer's image.
typedef struct {
    Capture *cap;
    Frame *frame;
    struct wl_output *fallback;
    Copy *copy;
    Shm shm[2];
    int back;
    uint32_t w, h, new_w, new_h, format, stride;
    bool has_format, ready, inverted;
    uint64_t retry_at;
} Taker;

static struct {
    struct wl_display *dpy;
    struct wl_registry *reg;
    struct wl_shm *shm;
    struct wl_seat *seat;
    struct wl_keyboard *kb;
    struct wl_pointer *ptr;
    struct ext_output_image_capture_source_manager_v1 *sources;
    struct ext_image_copy_capture_manager_v1 *captures;
    struct zwlr_screencopy_manager_v1 *copies;
    struct ext_data_control_manager_v1 *data;
    struct zwlr_virtual_pointer_manager_v1 *pointers;
    struct zwp_virtual_keyboard_manager_v1 *keyboards;
    Output outs[MAX_OUTPUTS];
    int out_n;
    char want[64];
    uint32_t shown; // the id of the captured output
    int wake;
    _Atomic bool on, taken;

    struct ext_image_capture_source_v1 *source;
    struct ext_image_copy_capture_cursor_session_v1 *cursor;
    Taker screen, image;
    Damage now, last;
    bool waiting;
    uint64_t waited;
    uint32_t cur[CURSOR_SIDE * CURSOR_SIDE], hot_x, hot_y, cur_w, cur_h;
    bool cur_in, cur_have;
    bool cur_works, paint, hyprland; // `paint`: the compositor puts the pointer into the picture

    // Guarded by `mu`, because input comes from the server's thread.
    pthread_mutex_t mu;
    struct zwlr_virtual_pointer_v1 *vptr;
    struct zwp_virtual_keyboard_v1 *vkb;
    struct xkb_context *xkb;
    struct xkb_keymap *map;
    struct xkb_state *state;
    char *map_text;
    bool held[256], button[5], fine, moved;
    int32_t x, y;

    struct ext_data_control_device_v1 *dev;
    struct ext_data_control_offer_v1 *offer;
    uint32_t offer_kinds;
    bool offer_ours, offer_secret;
    // From the client, for the desktop. Guarded by `mu`.
    uint8_t *clip;
    uint32_t clip_kind, clip_len;
} W = {.mu = PTHREAD_MUTEX_INITIALIZER};

static void wake(void) {
    uint64_t one = 1;
    if (write(W.wake, &one, sizeof one) < 0) {}
}

static uint32_t ms(void) { return (uint32_t)(now_us() / 1000); }

// ---------------------------------------------------------------------------
// Buffers

static void shm_free(Shm *s) {
    if (s->buf) wl_buffer_destroy(s->buf);
    if (s->px) munmap(s->px, s->len);
    *s = (Shm){0};
}

static bool shm_new(Shm *s, uint32_t w, uint32_t h, uint32_t format, uint32_t stride) {
    size_t len = (size_t)stride * h;
    int fd = memfd_create("vein", MFD_CLOEXEC);
    if (fd < 0 || len > INT32_MAX || ftruncate(fd, (off_t)len)) return close(fd), false;
    s->px = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (s->px == MAP_FAILED) return s->px = NULL, close(fd), false;
    s->len = len;
    struct wl_shm_pool *p = wl_shm_create_pool(W.shm, fd, (int32_t)len);
    s->buf = wl_shm_pool_create_buffer(p, 0, (int32_t)w, (int32_t)h, (int32_t)stride, format);
    wl_shm_pool_destroy(p);
    close(fd);
    return true;
}

static void taker_close(Taker *t) {
    if (t == &W.screen) {
        server_lock();
        server_screen(NULL, 0, 0, 0);
        server_unlock();
    }
    if (t->frame) ext_image_copy_capture_frame_v1_destroy(t->frame);
    if (t->copy) zwlr_screencopy_frame_v1_destroy(t->copy);
    if (t->cap) ext_image_copy_capture_session_v1_destroy(t->cap);
    for (int i = 0; i < 2; i++) shm_free(&t->shm[i]);
    *t = (Taker){0};
}

// ---------------------------------------------------------------------------
// The screen

static void next_frame(Taker *t);

static void frame_transform(void *d, Frame *f, uint32_t v) {
    static uint32_t told;
    (void)f;
    if (d == &W.screen && v != told) told = v, server_say(v ? "this screen is turned, and shows sideways" : "this screen is upright again");
}
static void frame_damage(void *d, Frame *f, int32_t x, int32_t y, int32_t w, int32_t h) {
    (void)f;
    if (d != &W.screen) return;
    if (W.now.n == MAX_RECTS) W.now.all = true;
    else W.now.r[W.now.n].x = x, W.now.r[W.now.n].y = y, W.now.r[W.now.n].w = w, W.now.r[W.now.n].h = h, W.now.n++;
}
static void frame_time(void *d, Frame *f, uint32_t a, uint32_t b, uint32_t c) { (void)d, (void)f, (void)a, (void)b, (void)c; }

static void show_pointer(void) {
    uint32_t x = W.hot_x, y = W.hot_y;
    for (uint32_t w = W.cur_w, h = W.cur_h; w > CURSOR_SIDE || h > CURSOR_SIDE; w = (w + 1) / 2, h = (h + 1) / 2) x /= 2, y /= 2; // as cursor_fit did
    server_lock();
    server_cursor(W.cur_in && W.cur_have ? (const uint8_t *)W.cur : NULL, x, y);
    server_unlock();
}

static void open_taker(void);

// Hyprland (0.57 and before) gives a pointer image with nothing in it, whatever the pointer looks like. Then the
// compositor paints the pointer into the picture. Elsewhere an empty image is a hidden pointer, once one was not empty.
static void judge_pointer(const uint32_t *px, size_t n) {
    bool empty = true;
    for (size_t i = 0; empty && i < n; i++) empty = !(px[i] >> 24);
    if (!empty) W.cur_works = true;
    bool paint = empty && (W.hyprland || !W.cur_works);
    W.cur_have = !empty;
    if (paint == W.paint) return;
    W.paint = paint;
    server_say(paint ? "this desktop does not tell what the pointer looks like, so it is part of the picture" : "the pointer is separate from the picture");
    if (W.screen.cap) taker_close(&W.screen), open_taker();
}

static void screen_ready(Taker *t) {
    bool whole = W.now.all || !W.now.n;
    atomic_store(&W.taken, false);
    server_lock();
    server_idle();
    server_screen(t->shm[t->back].px, t->w, t->h, t->stride);
    if (whole) server_damage(0, 0, t->w, t->h);
    for (uint32_t i = 0; !whole && i < W.now.n; i++)
        if (W.now.r[i].x >= 0 && W.now.r[i].y >= 0 && W.now.r[i].w > 0 && W.now.r[i].h > 0)
            server_damage((uint32_t)W.now.r[i].x, (uint32_t)W.now.r[i].y, (uint32_t)W.now.r[i].w, (uint32_t)W.now.r[i].h);
    server_frame();
    server_unlock();
    t->back = !t->back;
    W.last = W.now, W.last.all = whole;
    // Ask for the next one when this one is on its way. The compositor joins the changes until then.
    W.waiting = true, W.waited = now_us();
}

static void frame_ready(void *d, Frame *f) {
    Taker *t = d;
    ext_image_copy_capture_frame_v1_destroy(f);
    t->frame = NULL;
    if (t == &W.screen) return screen_ready(t);
    uint32_t *px = malloc((size_t)t->w * t->h * 4);
    if (!px) abort();
    memcpy(px, t->shm[0].px, (size_t)t->w * t->h * 4);
    judge_pointer(px, (size_t)t->w * t->h);
    uint32_t hx = 0, hy = 0;
    W.cur_w = t->w, W.cur_h = t->h;
    cursor_fit(px, t->w, t->h, &hx, &hy, W.cur);
    free(px);
    show_pointer();
    next_frame(t);
}

static void frame_failed(void *d, Frame *f, uint32_t why) {
    Taker *t = d;
    ext_image_copy_capture_frame_v1_destroy(f);
    t->frame = NULL;
    // With new constraints a `done` follows, or came already.
    t->retry_at = now_us() + (why == EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_BUFFER_CONSTRAINTS ? 20000 : 100000);
}
static const struct ext_image_copy_capture_frame_v1_listener on_frame = {frame_transform, frame_damage, frame_time, frame_ready, frame_failed};

static void buffers(Taker *t, uint32_t w, uint32_t h, uint32_t format, uint32_t stride) {
    if (t == &W.screen) {
        server_lock();
        server_screen(NULL, 0, 0, 0);
        server_unlock();
        server_say("screen %ux%u", w, h);
        W.last.all = true, W.waiting = false;
    }
    for (int i = 0; i < 2; i++) shm_free(&t->shm[i]);
    t->w = w, t->h = h, t->stride = stride, t->format = format, t->back = 0;
    for (int i = 0; i < (t == &W.screen ? 2 : 1); i++)
        if (!shm_new(&t->shm[i], w, h, format, stride)) abort();
}

// Sway on Debian 13 and older wlroots compositors expose screencopy v2.
// The first frame includes the whole screen, even if nothing is changing.
static void copy_failed(void *d, Copy *f) {
    Taker *t = d;
    zwlr_screencopy_frame_v1_destroy(f);
    t->copy = NULL;
    t->ready = false;
    t->retry_at = now_us() + 500000;
}
static void copy_buffer(void *d, Copy *f, uint32_t format, uint32_t w, uint32_t h, uint32_t stride) {
    Taker *t = d;
    if (!w || !h || w > SERVER_MAX_DIM || h > SERVER_MAX_DIM || stride < w * 4 || stride > 4 * SERVER_MAX_DIM ||
        (format != WL_SHM_FORMAT_XRGB8888 && format != WL_SHM_FORMAT_ARGB8888 &&
         format != WL_SHM_FORMAT_XBGR8888 && format != WL_SHM_FORMAT_ABGR8888)) {
        server_say("unsupported screencopy size or colour format");
        return copy_failed(d, f);
    }
    if (w != t->w || h != t->h || format != t->format || stride != t->stride) {
        buffers(t, w, h, format, stride);
        t->ready = false;
    }
    if (t->ready) zwlr_screencopy_frame_v1_copy_with_damage(f, t->shm[t->back].buf);
    else zwlr_screencopy_frame_v1_copy(f, t->shm[t->back].buf);
}
static void copy_flags(void *d, Copy *f, uint32_t flags) {
    (void)f;
    ((Taker *)d)->inverted = flags & ZWLR_SCREENCOPY_FRAME_V1_FLAGS_Y_INVERT;
}
static void copy_damage(void *d, Copy *f, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    (void)f;
    frame_damage(d, NULL, (int32_t)x, (int32_t)y, (int32_t)w, (int32_t)h);
}
static void copy_ready(void *d, Copy *f, uint32_t a, uint32_t b, uint32_t c) {
    (void)a, (void)b, (void)c;
    Taker *t = d;
    zwlr_screencopy_frame_v1_destroy(f);
    t->copy = NULL;
    t->ready = true;
    uint8_t *px = t->shm[t->back].px;
    if (t->inverted) {
        uint8_t row[4 * SERVER_MAX_DIM];
        for (uint32_t y = 0; y < t->h / 2; y++) {
            uint8_t *top = px + y * t->stride, *bottom = px + (t->h - y - 1) * t->stride;
            memcpy(row, top, t->stride);
            memcpy(top, bottom, t->stride);
            memcpy(bottom, row, t->stride);
        }
        W.now.all = true;
    }
    if (t->format == WL_SHM_FORMAT_XBGR8888 || t->format == WL_SHM_FORMAT_ABGR8888) {
        for (uint32_t y = 0; y < t->h; y++) {
            uint8_t *p = px + y * t->stride;
            for (uint32_t x = 0; x < t->w; x++, p += 4) {
                uint8_t r = p[0];
                p[0] = p[2], p[2] = r;
            }
        }
    }
    screen_ready(t);
}
static const struct zwlr_screencopy_frame_v1_listener on_copy = {copy_buffer, copy_flags, copy_ready, copy_failed, copy_damage};

static void next_frame(Taker *t) {
    if (t->fallback) {
        if (t->copy) return;
        W.now = (Damage){0};
        t->retry_at = 0;
        t->copy = zwlr_screencopy_manager_v1_capture_output(W.copies, 1, t->fallback);
        zwlr_screencopy_frame_v1_add_listener(t->copy, &on_copy, t);
        return;
    }
    if (t->frame || !t->ready) return;
    t->retry_at = 0;
    t->frame = ext_image_copy_capture_session_v1_create_frame(t->cap);
    ext_image_copy_capture_frame_v1_add_listener(t->frame, &on_frame, t);
    ext_image_copy_capture_frame_v1_attach_buffer(t->frame, t->shm[t->back].buf);
    if (t == &W.screen && !W.last.all) {
        // This buffer missed the last frame.
        for (uint32_t i = 0; i < W.last.n; i++) ext_image_copy_capture_frame_v1_damage_buffer(t->frame, W.last.r[i].x, W.last.r[i].y, W.last.r[i].w, W.last.r[i].h);
    } else {
        ext_image_copy_capture_frame_v1_damage_buffer(t->frame, 0, 0, (int32_t)t->w, (int32_t)t->h);
    }
    if (t == &W.screen) W.now.n = 0, W.now.all = false;
    ext_image_copy_capture_frame_v1_capture(t->frame);
}

static void cap_size(void *d, Capture *c, uint32_t w, uint32_t h) { (void)c, ((Taker *)d)->new_w = w, ((Taker *)d)->new_h = h; }
static void cap_shm(void *d, Capture *c, uint32_t f) {
    (void)c;
    Taker *t = d;
    // The two that hold the pixels as the wire wants them.
    if (f != WL_SHM_FORMAT_XRGB8888 && f != WL_SHM_FORMAT_ARGB8888) return;
    // A pointer needs its alpha, a screen does not.
    if (!t->has_format || f == (t == &W.image ? WL_SHM_FORMAT_ARGB8888 : WL_SHM_FORMAT_XRGB8888)) t->format = f;
    t->has_format = true;
}
static void cap_dev(void *d, Capture *c, struct wl_array *a) { (void)d, (void)c, (void)a; }
static void cap_dma(void *d, Capture *c, uint32_t f, struct wl_array *a) { (void)d, (void)c, (void)f, (void)a; }
static void cap_done(void *d, Capture *c) {
    (void)c;
    Taker *t = d;
    bool screen = t == &W.screen;
    if (!t->has_format || !t->new_w || !t->new_h || t->new_w > SERVER_MAX_DIM || t->new_h > SERVER_MAX_DIM) {
        if (screen) server_say(t->has_format ? "this screen has a size that does not work" : "this screen has colours that do not work yet, such as HDR");
        t->ready = false;
        return;
    }
    if (t->new_w != t->w || t->new_h != t->h || !t->shm[0].buf)
        buffers(t, t->new_w, t->new_h, t->format, t->new_w * 4);
    t->ready = true;
    if (!screen || !W.waiting) next_frame(t);
}
static void cap_stopped(void *d, Capture *c) {
    (void)c;
    Taker *t = d;
    bool screen = t == &W.screen;
    taker_close(t);
    if (screen) W.screen.retry_at = now_us() + 500000;
}
static const struct ext_image_copy_capture_session_v1_listener on_cap = {cap_size, cap_shm, cap_dev, cap_dma, cap_done, cap_stopped};

static void cur_enter(void *d, struct ext_image_copy_capture_cursor_session_v1 *s) { (void)d, (void)s, W.cur_in = true, show_pointer(); }
static void cur_leave(void *d, struct ext_image_copy_capture_cursor_session_v1 *s) { (void)d, (void)s, W.cur_in = false, show_pointer(); }
static void cur_at(void *d, struct ext_image_copy_capture_cursor_session_v1 *s, int32_t x, int32_t y) {
    (void)d, (void)s;
    server_lock();
    server_cursor_at(x, y);
    server_unlock();
}
static void cur_hot(void *d, struct ext_image_copy_capture_cursor_session_v1 *s, int32_t x, int32_t y) {
    (void)d, (void)s;
    if ((uint32_t)x == W.hot_x && (uint32_t)y == W.hot_y) return;
    W.hot_x = x < 0 ? 0 : (uint32_t)x, W.hot_y = y < 0 ? 0 : (uint32_t)y;
    show_pointer();
}
static const struct ext_image_copy_capture_cursor_session_v1_listener on_cur = {cur_enter, cur_leave, cur_at, cur_hot};

static void close_screen(void) {
    taker_close(&W.image);
    if (W.cursor) ext_image_copy_capture_cursor_session_v1_destroy(W.cursor), W.cursor = NULL;
    taker_close(&W.screen);
    if (W.source) ext_image_capture_source_v1_destroy(W.source), W.source = NULL;
    W.waiting = false;
}

static const Output *pick(void) {
    for (int i = 0; i < W.out_n; i++)
        if (*W.want && !strcmp(W.outs[i].name, W.want)) return &W.outs[i];
    return W.out_n && !*W.want ? &W.outs[0] : NULL;
}

static void open_taker(void) {
    W.last.all = true, W.waiting = false;
    W.screen.cap = ext_image_copy_capture_manager_v1_create_session(W.captures, W.source, W.paint ? EXT_IMAGE_COPY_CAPTURE_MANAGER_V1_OPTIONS_PAINT_CURSORS : 0);
    ext_image_copy_capture_session_v1_add_listener(W.screen.cap, &on_cap, &W.screen);
}

static void open_screen(void) {
    const Output *o = pick();
    if (!o) {
        W.screen.retry_at = now_us() + 500000;
        return;
    }
    // Keep the pointer mapped to this output across capture restarts. On a
    // headless seat it can be the only pointer. Removing it before replacing
    // it invalidates the wl_pointer used below for cursor capture on Sway.
    if (!W.vptr || W.shown != o->id) {
        pthread_mutex_lock(&W.mu);
        struct zwlr_virtual_pointer_v1 *old = W.vptr;
        W.vptr = zwlr_virtual_pointer_manager_v1_create_virtual_pointer_with_output(W.pointers, W.seat, o->out);
        if (old) zwlr_virtual_pointer_v1_destroy(old);
        pthread_mutex_unlock(&W.mu);
        W.shown = o->id;
    }
    if (!W.sources || !W.captures) {
        W.screen.fallback = o->out;
        return next_frame(&W.screen);
    }
    W.source = ext_output_image_capture_source_manager_v1_create_source(W.sources, o->out);
    open_taker();
    W.cur_in = W.cur_have = false, W.hot_x = W.hot_y = 0;
    if (!W.ptr) return;
    W.cursor = ext_image_copy_capture_manager_v1_create_pointer_cursor_session(W.captures, W.source, W.ptr);
    ext_image_copy_capture_cursor_session_v1_add_listener(W.cursor, &on_cur, NULL);
    W.image.cap = ext_image_copy_capture_cursor_session_v1_get_capture_session(W.cursor);
    ext_image_copy_capture_session_v1_add_listener(W.image.cap, &on_cap, &W.image);
}

// ---------------------------------------------------------------------------
// Input

// Called with mu held.
static void set_keymap(const char *text) {
    struct xkb_keymap *m = text ? xkb_keymap_new_from_string(W.xkb, text, XKB_KEYMAP_FORMAT_TEXT_V1, 0) : xkb_keymap_new_from_names(W.xkb, NULL, 0);
    if (!m) return;
    char *own = xkb_keymap_get_as_string(m, XKB_KEYMAP_FORMAT_TEXT_V1);
    size_t len = strlen(own) + 1;
    int fd = memfd_create("vein-keymap", MFD_CLOEXEC);
    if (fd >= 0 && write(fd, own, len) == (ssize_t)len) zwp_virtual_keyboard_v1_keymap(W.vkb, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, (uint32_t)len);
    close(fd);
    free(own);
    if (W.state) xkb_state_unref(W.state);
    if (W.map) xkb_keymap_unref(W.map);
    W.map = m, W.state = xkb_state_new(m);
}

static void kb_keymap(void *d, struct wl_keyboard *k, uint32_t format, int32_t fd, uint32_t size) {
    (void)d, (void)k;
    char *p = format == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 ? mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    close(fd);
    if (p == MAP_FAILED) return;
    char *text = strndup(p, size);
    munmap(p, size);
    pthread_mutex_lock(&W.mu);
    // The compositor also reports the map that this program gave it.
    if (text && (!W.map_text || strcmp(text, W.map_text))) {
        char *ours = W.map ? xkb_keymap_get_as_string(W.map, XKB_KEYMAP_FORMAT_TEXT_V1) : NULL;
        if (!ours || strcmp(ours, text)) set_keymap(text);
        free(ours);
        free(W.map_text);
        W.map_text = text, text = NULL;
    }
    pthread_mutex_unlock(&W.mu);
    free(text);
}
static void kb_enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *f, struct wl_array *a) { (void)d, (void)k, (void)s, (void)f, (void)a; }
static void kb_leave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *f) { (void)d, (void)k, (void)s, (void)f; }
static void kb_key(void *d, struct wl_keyboard *k, uint32_t s, uint32_t t, uint32_t c, uint32_t v) { (void)d, (void)k, (void)s, (void)t, (void)c, (void)v; }
static void kb_mods(void *d, struct wl_keyboard *k, uint32_t s, uint32_t a, uint32_t b, uint32_t c, uint32_t g) { (void)d, (void)k, (void)s, (void)a, (void)b, (void)c, (void)g; }
static void kb_repeat(void *d, struct wl_keyboard *k, int32_t r, int32_t w) { (void)d, (void)k, (void)r, (void)w; }
static const struct wl_keyboard_listener on_kb = {kb_keymap, kb_enter, kb_leave, kb_key, kb_mods, kb_repeat};

static void press(uint16_t c, bool down) {
    if (W.held[c] == down || !W.state) return;
    W.held[c] = down;
    xkb_state_update_key(W.state, c + 8u, down ? XKB_KEY_DOWN : XKB_KEY_UP);
    zwp_virtual_keyboard_v1_key(W.vkb, ms(), c, down);
    zwp_virtual_keyboard_v1_modifiers(W.vkb, xkb_state_serialize_mods(W.state, XKB_STATE_MODS_DEPRESSED), xkb_state_serialize_mods(W.state, XKB_STATE_MODS_LATCHED),
                                      xkb_state_serialize_mods(W.state, XKB_STATE_MODS_LOCKED), xkb_state_serialize_layout(W.state, XKB_STATE_LAYOUT_EFFECTIVE));
}

static void button(int b, bool down) {
    if (W.button[b] == down) return;
    W.button[b] = down;
    if (W.moved) zwlr_virtual_pointer_v1_motion_absolute(W.vptr, ms(), (uint32_t)W.x, (uint32_t)W.y, 32767, 32767), W.moved = false;
    zwlr_virtual_pointer_v1_button(W.vptr, ms(), 0x110u + (uint32_t)b, down);
}

static void wheel(uint32_t axis, int32_t v) {
    // 120 is one notch, which is 15 units here. A part of a notch comes from a trackpad: said to be a wheel, it becomes a
    // large step. The source goes last, because compositors keep it with the axis that came before it.
    wl_fixed_t f = wl_fixed_from_double(v / 8.0);
    if (v % 120) zwlr_virtual_pointer_v1_axis(W.vptr, ms(), axis, f);
    else zwlr_virtual_pointer_v1_axis_discrete(W.vptr, ms(), axis, f, v / 120);
    zwlr_virtual_pointer_v1_axis_source(W.vptr, v % 120 ? WL_POINTER_AXIS_SOURCE_CONTINUOUS : WL_POINTER_AXIS_SOURCE_WHEEL);
}

static void way_input(const WireEvent *e) {
    enum { WHEEL = 8, HWHEEL = 6, WHEEL_FINE = 11, HWHEEL_FINE = 12 };
    pthread_mutex_lock(&W.mu);
    if (e->type == 0) {
        if (W.vptr) {
            if (W.moved) zwlr_virtual_pointer_v1_motion_absolute(W.vptr, ms(), (uint32_t)W.x, (uint32_t)W.y, 32767, 32767);
            if (e->dev == DEV_TABLET) zwlr_virtual_pointer_v1_frame(W.vptr);
        }
        W.moved = false;
        wl_display_flush(W.dpy);
    } else if (e->type == 1 && (e->value == 0 || e->value == 1)) {
        if (e->dev == DEV_KEYBOARD && e->code >= 1 && e->code < 249) press(e->code, e->value);
        else if (e->dev == DEV_TABLET && e->code >= 0x110 && e->code <= 0x114 && W.vptr) button(e->code - 0x110, e->value);
    } else if (e->type == 3 && e->dev == DEV_TABLET && e->code < 2 && e->value >= 0 && e->value <= 32767) {
        *(e->code ? &W.y : &W.x) = e->value;
        W.moved = true;
    } else if (e->type == 2 && e->dev == DEV_TABLET && W.vptr && e->value > -100000 && e->value < 100000) {
        // Clients that send fine steps send whole notches too. Down is positive here.
        if (e->code == WHEEL_FINE || e->code == HWHEEL_FINE) W.fine = true;
        if (e->code == WHEEL_FINE) wheel(WL_POINTER_AXIS_VERTICAL_SCROLL, -e->value);
        if (e->code == HWHEEL_FINE) wheel(WL_POINTER_AXIS_HORIZONTAL_SCROLL, e->value);
        if (e->code == WHEEL && !W.fine) wheel(WL_POINTER_AXIS_VERTICAL_SCROLL, -e->value * 120);
        if (e->code == HWHEEL && !W.fine) wheel(WL_POINTER_AXIS_HORIZONTAL_SCROLL, e->value * 120);
    }
    pthread_mutex_unlock(&W.mu);
}

static void way_release(void) {
    pthread_mutex_lock(&W.mu);
    free(W.clip);
    W.clip = NULL;
    for (uint16_t c = 0; c < 256; c++)
        if (W.held[c]) press(c, false);
    for (int b = 0; b < 5; b++)
        if (W.button[b] && W.vptr) button(b, false);
    if (W.vptr) zwlr_virtual_pointer_v1_frame(W.vptr);
    W.moved = W.fine = false;
    wl_display_flush(W.dpy);
    pthread_mutex_unlock(&W.mu);
}

// ---------------------------------------------------------------------------
// Clipboard

enum { HAS_UTF8 = 1, HAS_UTF8_X = 2, HAS_TEXT = 4, HAS_PNG = 8 };

static void offer_type(void *d, struct ext_data_control_offer_v1 *o, const char *t) {
    (void)d, (void)o;
    if (!strcmp(t, OURS)) W.offer_ours = true;
    // Password managers mark what must not leave this program.
    if (!strcmp(t, "x-kde-passwordManagerHint")) W.offer_secret = true;
    if (!strcmp(t, "text/plain;charset=utf-8")) W.offer_kinds |= HAS_UTF8;
    if (!strcmp(t, "UTF8_STRING")) W.offer_kinds |= HAS_UTF8_X;
    if (!strcmp(t, "text/plain")) W.offer_kinds |= HAS_TEXT;
    if (!strcmp(t, "image/png")) W.offer_kinds |= HAS_PNG;
}
static const struct ext_data_control_offer_v1_listener on_offer = {offer_type};

static void dev_offer(void *d, struct ext_data_control_device_v1 *v, struct ext_data_control_offer_v1 *o) {
    (void)d, (void)v;
    W.offer_kinds = 0, W.offer_ours = W.offer_secret = false;
    ext_data_control_offer_v1_add_listener(o, &on_offer, NULL);
}
static void dev_selection(void *d, struct ext_data_control_device_v1 *v, struct ext_data_control_offer_v1 *o) {
    (void)d, (void)v;
    if (W.offer) ext_data_control_offer_v1_destroy(W.offer);
    W.offer = o;
    uint32_t session = server_clip_session();
    if (!o || !W.offer_kinds || W.offer_ours || W.offer_secret || !session) return;
    int fd[2];
    if (pipe2(fd, O_CLOEXEC)) return;
    uint32_t k = W.offer_kinds;
    ext_data_control_offer_v1_receive(o, k & HAS_UTF8 ? "text/plain;charset=utf-8" : k & HAS_UTF8_X ? "UTF8_STRING" : k & HAS_TEXT ? "text/plain" : "image/png", fd[1]);
    wl_display_flush(W.dpy);
    close(fd[1]);
    pipe_read(fd[0], k & ~(uint32_t)HAS_PNG ? CLIP_TEXT : CLIP_PNG, session);
}
static void dev_finished(void *d, struct ext_data_control_device_v1 *v) {
    (void)d;
    ext_data_control_device_v1_destroy(v);
    W.dev = NULL;
}
static void dev_primary(void *d, struct ext_data_control_device_v1 *v, struct ext_data_control_offer_v1 *o) {
    (void)d, (void)v;
    if (o) ext_data_control_offer_v1_destroy(o);
}
static const struct ext_data_control_device_v1_listener on_dev = {dev_offer, dev_selection, dev_finished, dev_primary};

// What the desktop holds of ours, until something else is copied.
static void src_send(void *d, struct ext_data_control_source_v1 *s, const char *type, int32_t fd) {
    (void)s;
    const Clip *c = d;
    if (strcmp(type, OURS)) pipe_write(fd, c->data, c->len, NULL, 0);
    else close(fd);
}
static void src_gone(void *d, struct ext_data_control_source_v1 *s) {
    ext_data_control_source_v1_destroy(s);
    free(((Clip *)d)->data);
    free(d);
}
static const struct ext_data_control_source_v1_listener on_src = {src_send, src_gone};

static void put_clip(void) {
    pthread_mutex_lock(&W.mu);
    Clip p = {W.clip_kind, W.clip_len, W.clip};
    W.clip = NULL;
    pthread_mutex_unlock(&W.mu);
    if (!p.data) return;
    if (!W.dev) return free(p.data);
    Clip *keep = malloc(sizeof *keep);
    if (!keep) abort();
    *keep = p;
    struct ext_data_control_source_v1 *s = ext_data_control_manager_v1_create_data_source(W.data);
    ext_data_control_source_v1_add_listener(s, &on_src, keep);
    ext_data_control_source_v1_offer(s, OURS);
    static const char *const text[] = {"text/plain;charset=utf-8", "text/plain", "UTF8_STRING", "STRING", "TEXT"};
    if (p.kind == CLIP_PNG) ext_data_control_source_v1_offer(s, "image/png");
    else
        for (size_t i = 0; i < sizeof text / sizeof *text; i++) ext_data_control_source_v1_offer(s, text[i]);
    ext_data_control_device_v1_set_selection(W.dev, s);
}

static void way_clip(uint32_t kind, uint8_t *data, uint32_t len) {
    pthread_mutex_lock(&W.mu);
    free(W.clip);
    W.clip = data, W.clip_kind = kind, W.clip_len = len;
    pthread_mutex_unlock(&W.mu);
    wake();
}

// ---------------------------------------------------------------------------
// Set-up

static void out_geometry(void *d, struct wl_output *o, int32_t x, int32_t y, int32_t w, int32_t h, int32_t s, const char *a, const char *b, int32_t t) { (void)d, (void)o, (void)x, (void)y, (void)w, (void)h, (void)s, (void)a, (void)b, (void)t; }
static void out_mode(void *d, struct wl_output *o, uint32_t f, int32_t w, int32_t h, int32_t r) { (void)d, (void)o, (void)f, (void)w, (void)h, (void)r; }
static void out_done(void *d, struct wl_output *o) { (void)d, (void)o; }
static void out_scale(void *d, struct wl_output *o, int32_t s) { (void)d, (void)o, (void)s; }
static void out_name(void *d, struct wl_output *o, const char *n) {
    (void)d;
    for (int i = 0; i < W.out_n; i++)
        if (W.outs[i].out == o) snprintf(W.outs[i].name, sizeof W.outs[i].name, "%s", n);
}
static void out_text(void *d, struct wl_output *o, const char *t) { (void)d, (void)o, (void)t; }
static const struct wl_output_listener on_out = {out_geometry, out_mode, out_done, out_scale, out_name, out_text};

static void seat_caps(void *d, struct wl_seat *s, uint32_t c) {
    (void)d;
    if (c & WL_SEAT_CAPABILITY_KEYBOARD && !W.kb) W.kb = wl_seat_get_keyboard(s), wl_keyboard_add_listener(W.kb, &on_kb, NULL);
    if (c & WL_SEAT_CAPABILITY_POINTER && !W.ptr) W.ptr = wl_seat_get_pointer(s);
    if (!(c & WL_SEAT_CAPABILITY_POINTER) && W.ptr) {
        if (wl_pointer_get_version(W.ptr) >= WL_POINTER_RELEASE_SINCE_VERSION) wl_pointer_release(W.ptr);
        else wl_pointer_destroy(W.ptr);
        W.ptr = NULL;
    }
}
static void seat_name(void *d, struct wl_seat *s, const char *n) { (void)d, (void)s, (void)n; }
static const struct wl_seat_listener on_seat = {seat_caps, seat_name};

static void reg_add(void *d, struct wl_registry *r, uint32_t id, const char *i, uint32_t v) {
    (void)d;
#define BIND(field, type, ver) \
    if (!strcmp(i, type##_interface.name)) W.field = wl_registry_bind(r, id, &type##_interface, v < (ver) ? v : (ver))
    BIND(shm, wl_shm, 1);
    BIND(sources, ext_output_image_capture_source_manager_v1, 1);
    BIND(captures, ext_image_copy_capture_manager_v1, 1);
    BIND(data, ext_data_control_manager_v1, 1);
    if (v >= 2) {
        BIND(copies, zwlr_screencopy_manager_v1, 2);
        BIND(pointers, zwlr_virtual_pointer_manager_v1, 2);
    }
    BIND(keyboards, zwp_virtual_keyboard_manager_v1, 1);
#undef BIND
    if (!strcmp(i, wl_seat_interface.name) && !W.seat) {
        W.seat = wl_registry_bind(r, id, &wl_seat_interface, v < 5 ? v : 5);
        wl_seat_add_listener(W.seat, &on_seat, NULL);
    }
    if (!strcmp(i, wl_output_interface.name) && W.out_n < MAX_OUTPUTS) {
        Output *o = &W.outs[W.out_n++];
        *o = (Output){wl_registry_bind(r, id, &wl_output_interface, v < 4 ? v : 4), id, ""};
        wl_output_add_listener(o->out, &on_out, NULL);
    }
}
static void reg_gone(void *d, struct wl_registry *r, uint32_t id) {
    (void)d, (void)r;
    for (int i = 0; i < W.out_n; i++)
        if (W.outs[i].id == id) {
            if (W.shown == id) {
                W.shown = 0;
                if (W.source || W.screen.fallback) close_screen(), W.screen.retry_at = now_us() + 300000;
            }
            wl_output_destroy(W.outs[i].out);
            W.outs[i] = W.outs[--W.out_n];
            return;
        }
}
static const struct wl_registry_listener on_reg = {reg_add, reg_gone};

static void *run(void *arg) {
    (void)arg;
    plat_exact();
    bool was = false;
    for (;;) {
        uint64_t now = now_us(), next = now + 1000000;
        bool on = atomic_load(&W.on);
        if (on != was) {
            was = on;
            if (!on) close_screen();
        }
        if (on && !W.screen.cap && !W.screen.fallback && now >= W.screen.retry_at) {
            if (W.source) close_screen();
            open_screen();
        }
        put_clip();
        if (W.waiting) {
            // Do not wait for a client that takes nothing.
            if (atomic_exchange(&W.taken, false) || now - W.waited > 50000) W.waiting = false, next_frame(&W.screen);
            else next = W.waited + 50000;
        }
        Taker *t[] = {&W.screen, &W.image};
        for (int i = 0; i < 2; i++) {
            if (!t[i]->retry_at) continue;
            if ((t[i]->cap || t[i]->fallback) && now >= t[i]->retry_at) next_frame(t[i]);
            else if (t[i]->retry_at < next) next = t[i]->retry_at;
        }
        while (wl_display_prepare_read(W.dpy)) wl_display_dispatch_pending(W.dpy);
        wl_display_flush(W.dpy);
        // A listener that just ran may have changed what to wait for.
        if (W.waiting && next > W.waited + 50000) next = W.waited + 50000;
        now = now_us();
        struct timespec ts = {0, next > now ? (long)((next - now) % 1000000) * 1000 : 0};
        if (next > now + 999999) ts = (struct timespec){1, 0};
        struct pollfd p[2] = {{wl_display_get_fd(W.dpy), POLLIN, 0}, {W.wake, POLLIN, 0}};
        ppoll(p, 2, &ts, NULL);
        if (p[0].revents) wl_display_read_events(W.dpy);
        else wl_display_cancel_read(W.dpy);
        uint64_t n;
        if (p[1].revents && read(W.wake, &n, sizeof n) < 0) {}
        wl_display_dispatch_pending(W.dpy);
        if (wl_display_get_error(W.dpy) || p[0].revents & (POLLHUP | POLLERR)) {
            // The desktop ended. The service starts this program again with the next one.
            server_say("the desktop closed the connection");
            exit(1);
        }
    }
    return NULL;
}

static bool way_start(const char *output, char *why, size_t why_len) {
    snprintf(W.want, sizeof W.want, "%s", output ? output : "");
    W.dpy = wl_display_connect(NULL);
    if (!W.dpy) return snprintf(why, why_len, "no Wayland desktop here"), false;
    W.reg = wl_display_get_registry(W.dpy);
    wl_registry_add_listener(W.reg, &on_reg, NULL);
    wl_display_roundtrip(W.dpy);
    bool capture = (W.sources && W.captures) || W.copies;
    if (!W.shm || !W.seat || !capture || !W.pointers || !W.keyboards) {
        snprintf(why, why_len, "this desktop lacks %s", !capture ? "a supported capture protocol" : !W.pointers ? "wlr-virtual-pointer v2" : !W.keyboards ? "virtual-keyboard" : "a seat or shared memory");
        wl_display_disconnect(W.dpy);
        return false;
    }
    W.wake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    W.hyprland = getenv("HYPRLAND_INSTANCE_SIGNATURE");
    W.xkb = xkb_context_new(0);
    pthread_mutex_lock(&W.mu);
    W.vkb = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(W.keyboards, W.seat);
    pthread_mutex_unlock(&W.mu);
    if (W.data) {
        W.dev = ext_data_control_manager_v1_get_data_device(W.data, W.seat);
        ext_data_control_device_v1_add_listener(W.dev, &on_dev, NULL);
    } else {
        server_say("this desktop does not share its clipboard");
    }
    wl_display_roundtrip(W.dpy);
    wl_display_roundtrip(W.dpy);
    pthread_mutex_lock(&W.mu);
    // No keyboard is plugged in, so the desktop named no layout.
    if (!W.map) set_keymap(NULL);
    pthread_mutex_unlock(&W.mu);
    if (*W.want && !pick()) {
        snprintf(why, why_len, "no screen has the name %s", W.want);
        return false;
    }
    pthread_t t;
    return !pthread_create(&t, NULL, run, NULL);
}

static void way_connected(bool on) {
    atomic_store(&W.on, on);
    wake();
}
static void way_taken(void) {
    atomic_store(&W.taken, true);
    wake();
}

const Desk desk_wayland = {"Wayland", way_start, way_input, way_release, way_clip, way_connected, way_taken};
