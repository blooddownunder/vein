// An isolated, deterministic display. Only accepts connections on loopback.
#include "server.h"
#include "seal.h"
#include "devices.h"
#include "plat.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { W = 640, H = 480 };
static uint32_t pixels[H][W];

static void input(const WireEvent *e) {
    if (e->type == 1) printf("key %u %d\n", e->code, e->value);
}
static void released(void) { puts("released"); }
static void connected(bool on, const char *who) {
    static bool active;
    if (active != on) puts(on ? "capture started" : "capture stopped");
    active = on;
    if (on) fprintf(stderr, "audience: %s\n", who);
}
static void clip(uint32_t kind, uint8_t *data, uint32_t len) {
    printf("clipboard %u %u\n", kind, len);
    free(data);
}
static void frame(uint32_t rgb, unsigned w, unsigned h) {
    if (!w || !h || w > W || h > H) return;
    server_lock();
    server_idle();
    for (unsigned y = 0; y < h; y++) for (unsigned x = 0; x < w; x++)
        pixels[y][x] = (rgb ^ ((x % 16) * (y % 16))) | 0xff000000;
    server_screen((const uint8_t *)pixels, w, h, W * 4);
    server_damage(0, 0, w, h);
    server_frame();
    server_unlock();
}
int main(int argc, char **argv) {
    if (argc != 4) return 2;
    setvbuf(stdout, NULL, _IOLBF, 0);
    ServerConfig s = {.host = "127.0.0.1", .port = atoi(argv[1]), .devices = argv[2],
        .workers = 2, .hz = 60, .video_off = true, .input = input, .input_release = released, .clip = clip, .connected = connected};
    char why[256] = "";
    bool viewer = !strcmp(argv[3], "--viewer");
    if (viewer) {
        // The simulator uses only a fresh managed invitation. No key files
        // from the developer's Mac or personal display are involved.
        plat_random(s.psk, sizeof s.psk);
        if (!devices_revoke(s.devices, 0)) return 1;
    } else {
#ifdef __APPLE__
        return 2; // The CryptoKit backend has no shared-key file loader.
#else
        if (!key_load(argv[3], s.psk)) return 1;
#endif
    }
    if (!server_start(&s, why, sizeof why)) return fprintf(stderr, "%s\n", why), 1;
    static uint8_t pointer[CURSOR_BYTES] = {0x55, 0x77, 0xdd, 0xff, [CURSOR_BYTES-1] = 0xff};
    server_lock();
    server_cursor(pointer, 1, 2);
    server_cursor_at(123, 145);
    server_unlock();
    frame(0x163d85, W, H);
    puts("ready");
    if (viewer && devices_command(s.devices, "invite", "Simulator", false)) return 1;
    char line[80];
    uint32_t previous = 0, audio_generation = 0;
    while (fgets(line, sizeof line, stdin)) {
        unsigned color, width, height;
        int x, y;
        if (sscanf(line, "pointer %d %d", &x, &y) == 2) {
            server_lock();
            server_cursor_at(x, y);
            server_unlock();
        }
        else if (sscanf(line, "resize %u %u %x", &width, &height, &color) == 3) frame(color, width, height);
        else if (sscanf(line, "frame %x", &color) == 1) frame(color, W, H);
        else if (!strcmp(line, "pause\n")) server_allow(false);
        else if (!strcmp(line, "suspend\n")) {
            server_suspend();
            if (server_clip_session()) abort();
            puts("suspended");
        }
        else if (!strcmp(line, "resume\n")) server_allow(true);
        else if (!strcmp(line, "audio\n") || !strcmp(line, "old-audio\n")) {
            uint32_t generation = server_media_generation();
            if (!strcmp(line, "old-audio\n")) {
                if (!audio_generation || generation == audio_generation) abort();
                generation = audio_generation;
            }
            int16_t pcm[AUDIO_FRAMES * 2];
            for (int i = 0; i < AUDIO_FRAMES; i++) pcm[2*i] = 8192, pcm[2*i+1] = -16384;
            for (int i = 0; i < 18; i++) server_sound_for(generation, pcm, 0);
            server_sound_for(generation, NULL, AUDIO_END);
        }
        else if (!strcmp(line, "copy\n")) {
            server_lock();
            previous = server_clip_session();
            audio_generation = server_media_generation();
            server_clip(previous, CLIP_TEXT, (const uint8_t *)"sample", 6);
            server_unlock();
        }
        else if (!strcmp(line, "delayed\n")) {
            server_lock();
            if (!previous || !server_clip_session() || previous == server_clip_session()) abort();
            server_clip(previous, CLIP_TEXT, (const uint8_t *)"stale", 5);
            server_unlock();
        }
    }
    return 0;
}
