// A Vein client that follows a script from standard input, on the apps' own client code. Runs on Linux.
// usage: drive HOST PORT KEYFILE < script
//   wait S | move X Y | press N | release N | click [N] | wheel UP | key CODE... (a chord) | down CODE | up CODE
//   type TEXT (US keys) | clip TEXT | clipfile KIND FILE | waitclip S FILE | shot FILE | sound FILE (starts) | cursor | stats | expect X Y RRGGBB
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "Decode.h"
#include "VeinCore.h"

Decoder *decoder_new(DecodeOut out, void *ctx) { (void)out; return ctx; }
void decoder_free(Decoder *d) { (void)d; }
bool decoder_push(Decoder *d, uint32_t p, bool k, const uint8_t *b, size_t n) { return (void)d, (void)p, (void)k, (void)b, (void)n, true; }

static VeinClient *c;
static uint8_t *fb;
static uint32_t w, h, shown;
static const char *sound_to;
static volatile bool over;
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec * 1e-9; }

static void pump(double s) {
    double end = now() + s;
    do {
        VeinFrame f;
        if (vein_frame_begin(c, &f)) {
            if (f.width != w || f.height != h) w = f.width, h = f.height, fb = realloc(fb, (size_t)w * h * 4);
            if (f.pixels) memcpy(fb, f.pixels, (size_t)w * h * 4);
            vein_frame_end(c);
            shown++;
        } else usleep(500);
    } while (now() < end);
}
static void *listen_in(void *a) {
    FILE *f = fopen(sound_to, "wb");
    float l[480], r[480], both[960];
    double due = now();
    for (; !over; (void)a) {
        vein_sound(c, l, r, 480);
        for (int i = 0; i < 480; i++) both[i * 2] = l[i], both[i * 2 + 1] = r[i];
        fwrite(both, 4, 960, f), fflush(f);
        due += 0.01;
        if (due > now()) usleep((useconds_t)((due - now()) * 1e6));
    }
    return NULL;
}
static void tap(int code, bool shift) {
    if (shift) vein_key(c, 42, true);
    vein_key(c, (uint16_t)code, true), vein_key(c, (uint16_t)code, false);
    if (shift) vein_key(c, 42, false);
    pump(0.03);
}
static void type(const char *t) {
    static const char *row[] = {"1234567890-=", "qwertyuiop[]", "asdfghjkl;'`", "\\zxcvbnm,./", "!@#$%^&*()_+", "QWERTYUIOP{}", "ASDFGHJKL:\"~", "|ZXCVBNM<>?"};
    static const int first[] = {2, 16, 30, 43};
    for (; *t; t++) {
        if (*t == ' ') { tap(57, false); continue; }
        for (int i = 0; i < 8; i++) {
            const char *p = strchr(row[i], *t);
            if (p) tap(first[i % 4] + (int)(p - row[i]), i > 3);
        }
    }
}
int main(int argc, char **argv) {
    if (argc != 4) return 2;
    char hex[65] = {0};
    uint8_t key[32];
    FILE *k = fopen(argv[3], "r");
    if (!k || fread(hex, 1, 64, k) != 64) return 2;
    fclose(k);
    for (int i = 0; i < 32; i++) sscanf(hex + i * 2, "%2hhx", &key[i]);
    setvbuf(stdout, NULL, _IOLBF, 0);
    c = vein_open(argv[1], (uint16_t)atoi(argv[2]), key, true, true);
    for (int i = 0; i < 500 && vein_state(c) == VEIN_CONNECTING; i++) usleep(20000);
    if (vein_state(c) != VEIN_CONNECTED) return puts("not connected"), 1;
    pump(1);
    printf("connected, %ux%u\n", w, h);
    char line[4096];
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\n")] = 0;
        char *a = strchr(line, ' ');
        if (a) *a++ = 0;
        else a = line + strlen(line);
        int x = 0, y = 0;
        unsigned rgb = 0;
        if (!strcmp(line, "wait")) pump(atof(a));
        else if (!strcmp(line, "move")) {
            if (sscanf(a, "%d %d", &x, &y) != 2 || (unsigned)x >= w || (unsigned)y >= h || !vein_has_picture(c))
                return puts("no picture at move coordinates"), 1;
            vein_pointer(c, w > 1 ? (x * 32767 + (int)w / 2) / ((int)w - 1) : 0, h > 1 ? (y * 32767 + (int)h / 2) / ((int)h - 1) : 0);
            pump(0.05);
        }
        else if (!strcmp(line, "press") || !strcmp(line, "release")) vein_button(c, (uint16_t)(0x110 + atoi(a)), *line == 'p'), pump(0.05);
        else if (!strcmp(line, "click")) vein_button(c, (uint16_t)(0x110 + atoi(a)), true), pump(0.05), vein_button(c, (uint16_t)(0x110 + atoi(a)), false), pump(0.1);
        else if (!strcmp(line, "wheel")) vein_wheel(c, 0, atoi(a)), pump(0.05);
        else if (!strcmp(line, "down") || !strcmp(line, "up")) vein_key(c, (uint16_t)atoi(a), *line == 'd');
        else if (!strcmp(line, "key")) {
            int code[8], n = 0;
            for (char *p = strtok(a, " "); p && n < 8; p = strtok(NULL, " ")) vein_key(c, (uint16_t)(code[n] = atoi(p)), true), n++, pump(0.02);
            while (n--) vein_key(c, (uint16_t)code[n], false), pump(0.02);
        } else if (!strcmp(line, "type")) type(a);
        else if (!strcmp(line, "clip")) vein_clip_send(c, 1, (uint8_t *)a, strlen(a)), pump(0.3);
        else if (!strcmp(line, "clipfile")) {
            char *p = strchr(a, ' ');
            FILE *f = p ? fopen(p + 1, "rb") : NULL;
            static uint8_t b[32 << 20];
            if (f) vein_clip_send(c, (uint32_t)atoi(a), b, fread(b, 1, sizeof b, f)), fclose(f), pump(1);
        } else if (!strcmp(line, "waitclip")) {
            char *p = strchr(a, ' ');
            uint32_t kind;
            uint8_t *d;
            size_t n;
            bool got = false;
            for (double end = now() + atof(a); now() < end && !got; pump(0.02))
                if ((got = vein_clip_take(c, &kind, &d, &n))) {
                    printf("clipboard: kind %u, %zu bytes", kind, n);
                    if (kind == 1 && n < 200) printf(": %.*s", (int)n, d);
                    puts("");
                    FILE *f = p ? fopen(p + 1, "wb") : NULL;
                    if (f) fwrite(d, 1, n, f), fclose(f);
                    free(d);
                }
            if (!got) puts("no clipboard came");
        } else if (!strcmp(line, "shot")) {
            FILE *f = fopen(a, "wb");
            pump(0.05);
            if (f) fwrite(&w, 4, 1, f), fwrite(&h, 4, 1, f), fwrite(fb, 4, (size_t)w * h, f), fclose(f);
        } else if (!strcmp(line, "sound")) {
            pthread_t t;
            sound_to = strdup(a);
            pthread_create(&t, NULL, listen_in, NULL);
        } else if (!strcmp(line, "expect")) {
            if (sscanf(a, "%d %d %x", &x, &y, &rgb) != 3 || (unsigned)x >= w || (unsigned)y >= h || !vein_has_picture(c))
                return puts("no picture at expected coordinates"), 1;
            const uint8_t *p = fb + ((size_t)y * w + (size_t)x) * 4;
            unsigned is = (unsigned)(p[2] << 16 | p[1] << 8 | p[0]);
            printf("%s: %d,%d is %06x\n", is == rgb ? "ok" : "WRONG", x, y, is);
            if (is != rgb) return 1;
        } else if (!strcmp(line, "cursor")) {
            // Draws the pointer in letters.
            static uint8_t px[64 * 64 * 4];
            int hx = 0, hy = 0;
            bool on = false, fresh = vein_cursor(c, px, &hx, &hy, &on);
            printf("pointer: %s, %s, hot spot %d,%d\n", fresh ? "new" : "same", on ? "shown" : "hidden", hx, hy);
            for (int r = 0; r < 28 && on; r++) {
                for (int q = 0; q < 32; q++) {
                    const uint8_t *p = px + (r * 64 + q) * 4;
                    putchar(q == hx && r == hy ? '+' : p[3] < 64 ? '.' : p[1] < 128 ? '#' : 'o');
                }
                puts("");
            }
        } else if (!strcmp(line, "stats")) {
            static VeinStats s0;
            static double t0;
            static uint32_t n0;
            VeinStats s = vein_stats(c);
            double t = now() - t0;
            if (t0 > 0) printf("shown %.0f/s, source %.0f/s, %.1f Mb/s, encode %.1f ms, rtt %.1f ms, input %.1f ms, lost %llu, sound %u ms, %u stalls\n", (shown - n0) / t, (double)(s.guest_frames - s0.guest_frames) / t,
                               (double)(s.bytes - s0.bytes) * 8e-6 / t, s.encode_us / 1e3, s.rtt_us / 1e3, s.input_us / 1e3, (unsigned long long)(s.lost - s0.lost), s.sound_ms, s.stalls);
            s0 = s, t0 = now(), n0 = shown;
        } else if (*line && *line != '#') printf("? %s\n", line);
        if (vein_state(c) != VEIN_CONNECTED) return puts("connection lost"), 1;
    }
    over = true;
    usleep(50000);
    vein_close(c);
    usleep(300000);
    return 0;
}
