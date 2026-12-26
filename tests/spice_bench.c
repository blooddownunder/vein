// Measures SPICE the way `vein --bench` measures Vein: distinct frame stamps, then key to pixel.
#include <spice-client.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "paint.h"

static struct {
    uint8_t *px;
    int stride, w;
    uint32_t stamp, frames, f0, lit, lat[4096], lats;
    uint64_t pressed, t0, b0;
    SpiceInputsChannel *in;
    SpiceChannel *disp;
    GMainLoop *loop;
    int tries, secs;
} B;

static uint64_t now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
}
static void look(void) {
    if (!B.px) return;
    uint32_t s = stamp_count(B.px, (uint32_t)B.stride), lit = stamp_light(B.px, (uint32_t)B.stride);
    if (s != B.stamp) B.stamp = s, B.frames++;
    if (lit != B.lit) {
        B.lit = lit;
        if (B.pressed && B.lats < 4096) B.lat[B.lats++] = (uint32_t)(now_us() - B.pressed);
        B.pressed = 0;
    }
}
static void on_invalidate(SpiceChannel *c, int x, int y, int w, int h, gpointer d) { (void)c, (void)x, (void)y, (void)w, (void)h, (void)d; look(); }
static void on_primary(SpiceChannel *c, int f, int w, int h, int stride, int id, void *px, gpointer d) { (void)c, (void)f, (void)h, (void)id, (void)d; B.px = px, B.stride = stride, B.w = w; }
static void on_gone(SpiceChannel *c, gpointer d) { (void)c, (void)d; B.px = NULL; }
static uint64_t rx(void) {
    gulong n = 0;
    g_object_get(B.disp, "total-read-bytes", &n, NULL);
    return n;
}
static int by_value(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}
static gboolean press(gpointer d) {
    (void)d;
    if (B.pressed && now_us() - B.pressed < 500000) return g_timeout_add(5, press, NULL), G_SOURCE_REMOVE;
    if (B.tries++ == 100) return g_main_loop_quit(B.loop), G_SOURCE_REMOVE;
    B.pressed = now_us();
    spice_inputs_channel_key_press(B.in, 0x39);
    spice_inputs_channel_key_release(B.in, 0x39);
    g_timeout_add(30 + (guint)(B.tries * 7919 % 23), press, NULL);
    return G_SOURCE_REMOVE;
}
static gboolean end_rate(gpointer d) {
    (void)d;
    double s = (double)(now_us() - B.t0) / 1e6;
    printf("spice: %.1f new frames/s, %.1f Mb/s\n", (B.frames - B.f0) / s, (double)(rx() - B.b0) * 8e-6 / s);
    press(NULL);
    return G_SOURCE_REMOVE;
}
static gboolean start_rate(gpointer d) {
    (void)d;
    B.f0 = B.frames, B.t0 = now_us(), B.b0 = rx();
    g_timeout_add((guint)B.secs * 1000, end_rate, NULL);
    return G_SOURCE_REMOVE;
}
static void on_channel(SpiceSession *s, SpiceChannel *c, gpointer d) {
    (void)s, (void)d;
    if (SPICE_IS_DISPLAY_CHANNEL(c)) {
        B.disp = c;
        g_signal_connect(c, "display-primary-create", G_CALLBACK(on_primary), NULL);
        g_signal_connect(c, "display-primary-destroy", G_CALLBACK(on_gone), NULL);
        g_signal_connect(c, "display-invalidate", G_CALLBACK(on_invalidate), NULL);
        spice_channel_connect(c);
    } else if (SPICE_IS_INPUTS_CHANNEL(c)) {
        B.in = SPICE_INPUTS_CHANNEL(c);
        spice_channel_connect(c);
    }
}
int main(int argc, char **argv) {
    B.secs = argc > 1 ? atoi(argv[1]) : 8;
    SpiceSession *s = spice_session_new();
    g_object_set(s, "uri", "spice://127.0.0.1:5930", NULL);
    g_signal_connect(s, "channel-new", G_CALLBACK(on_channel), NULL);
    spice_session_connect(s);
    B.loop = g_main_loop_new(NULL, FALSE);
    g_timeout_add(2000, start_rate, NULL);
    g_timeout_add(60000, (GSourceFunc)exit, NULL);
    g_main_loop_run(B.loop);
    qsort(B.lat, B.lats, sizeof *B.lat, by_value);
    if (B.lats) printf("spice: key to pixel %.1f ms median, %.1f ms p95, %u samples\n", B.lat[B.lats / 2] / 1e3, B.lat[B.lats * 95 / 100] / 1e3, B.lats);
    return 0;
}
