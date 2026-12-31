// Link the real iPhone client core with Linux's OpenSSL and CoreVideo shims.
// Record decoder input so the test can compare and decode the reassembled AU.
#include "Decode.h"
#include "VeinCore.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static DecodeOut display;
static void *client;
static atomic_int decoded;
static const char *output;

Decoder *decoder_new(DecodeOut cb, void *ctx) {
    display = cb;
    client = ctx;
    return (Decoder *)ctx;
}
void decoder_free(Decoder *d) { (void)d; }
bool decoder_push(Decoder *d, uint32_t picture, bool key, const uint8_t *data, size_t n) {
    // Simulate the decoder losing its session. The replacement IDR and
    // following P-picture must arrive in order with the correct key flags.
    if (picture == 1 && key) return false;
    if (picture != (uint32_t)atomic_load(&decoded) + 2 || key != (picture == 2)) abort();
    FILE *f = fopen(output, key ? "wb" : "ab");
    if (!f || fwrite(data, 1, n, f) != n || fclose(f)) abort();
    display(client, picture, d);
    atomic_fetch_add(&decoded, 1);
    return true;
}

int main(int argc, char **argv) {
    bool sound = argc == 5 && !strcmp(argv[4], "audio");
    bool watch = argc == 5 && !strcmp(argv[4], "view");
    bool claim = watch || (argc == 5 && !strcmp(argv[4], "control"));
    if (argc != 4 && !sound && !claim) return 2;
    uint8_t psk[32], token[32];
    FILE *f = fopen(argv[2], "rb");
    if (!f || fread(psk, 1, sizeof psk, f) != sizeof psk) return 3;
    if (claim && fread(token, 1, sizeof token, f) != sizeof token) return 3;
    fclose(f);
    output = argv[3];
    VeinClient *c = vein_open_device("127.0.0.1", atoi(argv[1]), psk, claim ? token : NULL, VEIN_CONNECT, sound, false);
    if (!c) return 3;
    bool shown = false;
    for (int i = 0; i < 500 && (!shown || atomic_load(&decoded) < 2); ++i) {
        VeinFrame frame;
        if (vein_frame_begin(c, &frame)) {
            if (frame.video && frame.width == 640 && frame.height == 360 &&
                frame.video_count == 40 * 23) shown = true;
            vein_frame_end(c);
        }
        usleep(10000);
    }
    if (!shown || atomic_load(&decoded) < 2) return 4;
    if (claim && (!vein_claimed(c) || vein_read_only(c) != watch)) return 7;
    if (sound) {
        bool heard = false;
        for (int i = 0; i < 200 && !heard; ++i) {
            float l[240], r[240];
            vein_sound(c, l, r, 240);
            for (int j = 0; j < 240; ++j)
                if (l[j] == 0.25f && r[j] == -0.5f) heard = true;
            usleep(5000);
        }
        if (!heard) return 6;
    }
    vein_pointer(c, 1234, 32767);
    vein_button(c, 0x110, true);
    vein_wheel(c, 0, -120);
    vein_button(c, 0x110, false);
    vein_key(c, 29, true);
    vein_key(c, 30, true);
    vein_key(c, 30, false);
    vein_key(c, 29, false);
    usleep(250000);
    if (!watch && vein_stats(c).input_us == 0) return 5;
    vein_close(c);
    usleep(100000);
    return 0;
}
