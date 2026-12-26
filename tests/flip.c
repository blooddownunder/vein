// Guest test program. Flips pre-drawn frames at up to 300 a second and stamps each with a
// counter in the top-left corner. A key press turns the key light on or off. See paint.h.
//   flip [text|photo|rect|movie|idle]
#include <drm/drm.h>
#include <drm/drm_mode.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "paint.h"

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}
static void die(const char *s) { perror(s), exit(1); }
static void block(uint32_t *p, uint32_t pitch, int x, uint32_t c) {
    for (int y = 0; y < 8; y++)
        for (int i = 0; i < 8; i++) p[y * pitch + x + i] = c;
}

int main(int argc, char **argv) {
    const char *what = argc > 1 ? argv[1] : "text";
    int fd = open("/dev/dri/card0", O_RDWR);
    if (fd < 0) die("card0");
    uint32_t crtc, conn;
    struct drm_mode_card_res res = {0};
    ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res);
    uint32_t crtcs[8], conns[8], fbs[8], encs[8];
    res.crtc_id_ptr = (uintptr_t)crtcs, res.connector_id_ptr = (uintptr_t)conns, res.fb_id_ptr = (uintptr_t)fbs, res.encoder_id_ptr = (uintptr_t)encs;
    if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res)) die("resources");
    crtc = crtcs[0], conn = conns[0];
    static struct drm_mode_modeinfo modes[128];
    struct drm_mode_get_connector c = {.connector_id = conn};
    ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c);
    c.count_props = c.count_encoders = 0;
    c.modes_ptr = (uintptr_t)modes;
    if (c.count_modes > 128) c.count_modes = 128;
    if (ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c) || !c.count_modes) die("connector");
    struct drm_mode_modeinfo m = modes[0];
    printf("MODE %ux%u@%u of %u\n", m.hdisplay, m.vdisplay, m.vrefresh, c.count_modes);

    uint32_t fb[MOVIE_BUFS], pitch = 0, w = m.hdisplay, h = m.vdisplay;
    uint32_t *px[MOVIE_BUFS];
    int idle = !strcmp(what, "idle");
    for (int i = 0; i < (int)bufs(what); i++) {
        struct drm_mode_create_dumb d = {.width = w, .height = h, .bpp = 32};
        if (ioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &d)) die("dumb");
        struct drm_mode_fb_cmd f = {.width = w, .height = h, .pitch = d.pitch, .bpp = 32, .depth = 24, .handle = d.handle};
        if (ioctl(fd, DRM_IOCTL_MODE_ADDFB, &f)) die("addfb");
        struct drm_mode_map_dumb mp = {.handle = d.handle};
        ioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &mp);
        px[i] = mmap(NULL, d.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)mp.offset);
        if (px[i] == MAP_FAILED) die("mmap");
        fb[i] = f.fb_id, pitch = d.pitch / 4;
        paint(px[i], pitch, w, h, what, (uint32_t)i);
    }
    struct drm_mode_crtc sc = {.crtc_id = crtc, .fb_id = fb[0], .set_connectors_ptr = (uintptr_t)&conn, .count_connectors = 1, .mode = m, .mode_valid = 1};
    if (ioctl(fd, DRM_IOCTL_MODE_SETCRTC, &sc)) die("setcrtc");

    struct pollfd in[8];
    int n_in = 0;
    for (int i = 0; i < 8; i++) {
        char p[32];
        snprintf(p, sizeof p, "/dev/input/event%d", i);
        int k = open(p, O_RDONLY | O_NONBLOCK);
        if (k >= 0) in[n_in++] = (struct pollfd){k, POLLIN, 0};
    }
    printf("READY %s, %d input devices\n", what, n_in);
    fflush(stdout);

    uint32_t frame = 0, last = 0, lit = 0, frozen = 0;
    double t0 = now(), due = t0;
    for (;;) {
        struct input_event e;
        int pressed = 0;
        poll(in, (nfds_t)n_in, idle || frozen ? 1000 : 0);
        for (int i = 0; i < n_in; i++)
            while (read(in[i].fd, &e, sizeof e) == sizeof e)
                if (e.type == EV_KEY && e.value == 1) {
                    if (e.code == KEY_S) frozen = 1;
                    pressed = 1;
                }
        if (frozen) continue;
        double early = due - now();
        if (early > 0 && !idle) usleep((useconds_t)(early * 1e6));
        due = (early < -0.1 ? now() : due) + 1.0 / (bufs(what) == BUFS ? 300 : 60);
        if (pressed) lit ^= 1;
        if (idle && !pressed) continue;
        frame++;
        int b = (int)buffer_of(what, frame);
        block(px[b], pitch, 0, stamp_colour(frame));
        block(px[b], pitch, LIGHT_X, lit ? 0xffffff : 0);
        struct drm_mode_crtc_page_flip pf = {.crtc_id = crtc, .fb_id = fb[b], .flags = DRM_MODE_PAGE_FLIP_EVENT};
        while (ioctl(fd, DRM_IOCTL_MODE_PAGE_FLIP, &pf))
            if (errno != EBUSY) die("flip");
        char done[256];
        if (read(fd, done, sizeof done) < 0) die("event");
        double t = now();
        if (t - t0 >= 2 && !idle) {
            printf("GUEST %.0f flips/s\n", (frame - last) / (t - t0));
            fflush(stdout);
            t0 = t, last = frame;
        }
    }
}
