// Runs the Apple networking core with several independent device credentials.
#include <assert.h>
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "VeinCore.h"
#include "devices.h"
#include "plat.h"

#ifdef __linux__
// Exercise both loopback families even on CI hosts whose /etc/hosts only
// lists one. Without AI_PASSIVE a null hostname returns loopback addresses.
int __real_getaddrinfo(const char *, const char *, const struct addrinfo *, struct addrinfo **);
int __wrap_getaddrinfo(const char *host, const char *port, const struct addrinfo *hints, struct addrinfo **out) {
    return __real_getaddrinfo(host && !strcmp(host, "dual.test") ? NULL : host, port, hints, out);
}
#endif

static int port;
static const char *dir;
static Device invite(const char *name, bool control) {
    Device d;
    assert(devices_invite(dir, name, control, &d));
    return d;
}
static void expect(VeinClient *c, VeinState state) {
    for (int i = 0; i < 350 && vein_state(c) != state; i++) usleep(10000);
    if (vein_state(c) != state) fprintf(stderr, "expected state %d, got %d\n", state, vein_state(c));
    assert(vein_state(c) == state);
}
static void picture(VeinClient *c, unsigned width, unsigned height, uint32_t rgb) {
    for (int i = 0; i < 400; i++) {
        VeinFrame f;
        if (vein_frame_begin(c, &f)) {
            bool ok = f.width == width && f.height == height;
            for (unsigned y = 0; y < height && ok; y++)
                for (unsigned x = 0; x < width && ok; x++)
                    ok = (((const uint32_t *)f.pixels)[y * width + x] & 0xffffff) == (rgb ^ ((x % 16) * (y % 16)));
            vein_frame_end(c);
            if (ok) return;
        }
        usleep(10000);
    }
    fprintf(stderr, "missing pixels for %06x in state %d\n", rgb, vein_state(c));
    abort();
}
static void frame(VeinClient *c, uint32_t rgb) { picture(c, 640, 480, rgb); }
static void cursor(VeinClient *c, int x, int y, bool shape) {
    int32_t px, py;
    uint8_t pixels[CURSOR_BYTES];
    int hx, hy;
    bool visible, placed = false;
    for (int i = 0; i < 200; i++) {
        if (shape && vein_cursor(c, pixels, &hx, &hy, &visible)) {
            assert(visible && hx == 1 && hy == 2 && pixels[0] == 0x55 && pixels[CURSOR_BYTES-1] == 0xff);
            shape = false;
        }
        if (vein_cursor_position(c, &px, &py)) placed = px == x && py == y;
        if (!shape && placed) return;
        usleep(10000);
    }
    fprintf(stderr, "missing remote cursor at %d,%d\n", x, y);
    abort();
}
static VeinClient *open_client(const uint8_t *key, Device *inv, VeinIntent intent, VeinState state) {
    VeinClient *c = vein_open_device("127.0.0.1", port, key, inv ? inv->key : NULL, intent, intent == VEIN_WATCH, true);
    assert(c);
    expect(c, state);
    assert(vein_claimed(c));
    char version[20];
    vein_server_version(c, version, sizeof version);
    assert(!strcmp(version, VEIN_RELEASE));
    return c;
}

// Keep a real second client in control throughout the simulator's view-only
// test. Only an explicit takeover on the phone should move this session.
static void laptop(void) {
    Device mine = invite("Laptop", true), phone = invite("Phone", true);
    uint8_t key[32];
    plat_random(key, sizeof key);
    VeinClient *c = open_client(key, &mine, VEIN_CONNECT, VEIN_CONNECTED);
    frame(c, 0x163d85);
    assert(!vein_read_only(c));
    char token[65];
    devices_hex(token, phone.key);
    puts(token);
    // The parent closes this pipe when the simulator tests have finished.
    assert(getchar() == EOF);
    expect(c, VEIN_MOVED);
    vein_close(c);
    c = open_client(key, NULL, VEIN_WATCH, VEIN_CONNECTED);
    assert(vein_read_only(c));
    frame(c, 0x163d85);
    vein_close(c);
}

static void observer_audio(VeinClient *controller, VeinClient *observer) {
    float l[480], r[480];
    puts("audio");
    bool heard = false;
    for (int i = 0; !heard && i < 100; i++) {
        usleep(10000);
        vein_sound(observer, l, r, 480);
        heard = l[300] == 0.25f && r[300] == -0.5f;
    }
    assert(heard);
    vein_sound(controller, l, r, 480);
    for (int i = 0; i < 480; i++) assert(!l[i] && !r[i]);
}

static void suspend_display(void) {
    Device laptop = invite("Laptop", true), phone = invite("Phone", true);
    uint8_t a[32], b[32];
    plat_random(a, sizeof a);
    plat_random(b, sizeof b);
    VeinClient *first = open_client(a, &laptop, VEIN_CONNECT, VEIN_CONNECTED);
    VeinClient *second = open_client(b, &phone, VEIN_WATCH, VEIN_CONNECTED);
    frame(first, 0x163d85);
    frame(second, 0x163d85);
    puts("copy");
    uint32_t kind;
    uint8_t *buf;
    size_t n;
    for (int i = 0;; i++) {
        if (vein_clip_take(first, &kind, &buf, &n)) break;
        assert(i < 100);
        usleep(10000);
    }
    free(buf);
    puts("suspend");
    char line[128];
    do assert(fgets(line, sizeof line, stdin)); while (strcmp(line, "suspended\n"));
    vein_key(first, 40, true);
    puts("frame 12fe12");
    puts("audio");
    usleep(250000);
    float l[480], r[480];
    vein_sound(second, l, r, 480);
    for (int i = 0; i < 480; i++) assert(!l[i] && !r[i]);
    // frame_begin reports only fresh pixels; late repairs of the old frame
    // may arrive, but no pixels from the suspended display may be sent.
    VeinClient *clients[] = {first, second};
    for (size_t i = 0; i < 2; i++) {
        VeinFrame image;
        if (vein_frame_begin(clients[i], &image)) {
            assert((*(const uint32_t *)image.pixels & 0xffffff) == 0x163d85);
            vein_frame_end(clients[i]);
        }
    }
    puts("resume");
    puts("delayed");
    puts("old-audio"); // The old capture queue drains after sharing resumes.
    frame(first, 0x12fe12);
    frame(second, 0x12fe12);
    usleep(50000);
    vein_sound(second, l, r, 480);
    for (int i = 0; i < 480; i++) assert(!l[i] && !r[i]);
    observer_audio(first, second);
    assert(!vein_clip_take(first, &kind, &buf, &n));
    vein_key(first, 41, true);
    usleep(50000);
    puts("pause");
    expect(first, VEIN_REVOKED);
    expect(second, VEIN_REVOKED);
    vein_close(first);
    vein_close(second);
}

int main(int argc, char **argv) {
    assert(argc == 3 || argc == 4);
    setvbuf(stdout, NULL, _IOLBF, 0);
    port = atoi(argv[1]);
    dir = argv[2];
    if (argc == 4 && !strcmp(argv[3], "laptop")) return laptop(), 0;
    if (argc == 4 && !strcmp(argv[3], "suspend")) return suspend_display(), 0;
    if (argc == 4 && !strcmp(argv[3], "cancel")) {
        uint8_t key[32], token[32];
        plat_random(key, sizeof key);
        plat_random(token, sizeof token);
        VeinClient *c = vein_open_device("dual.test", port, key, token, VEIN_TAKE_OVER, false, false);
        assert(c && getchar() == 'x');
        vein_close(c);
        // Keep the process alive past two receive timeouts. The parent
        // checks both sockets for further attempts after cancellation.
        usleep(650000);
        return 0;
    }
    if (argc == 4 && !strcmp(argv[3], "dual")) {
        Device device = invite("Dual stack", false);
        uint8_t key[32];
        plat_random(key, sizeof key);
        // Claim, resume with both credentials and reconnect with only the
        // saved key. The test server listens on IPv4 alone.
        for (int i = 0; i < 3; i++) {
            VeinClient *c = vein_open_device("dual.test", port, key, i < 2 ? device.key : NULL, VEIN_WATCH, false, false);
            assert(c);
            expect(c, VEIN_CONNECTED);
            assert(vein_claimed(c) && vein_read_only(c));
            frame(c, 0x163d85);
            vein_close(c);
        }
        return 0;
    }
    if (argc == 4) {
        assert(!strcmp(argv[3], "blank"));
        Device device = invite("Waiting for pixels", false);
        uint8_t key[32];
        plat_random(key, sizeof key);
        VeinClient *c = open_client(key, &device, VEIN_WATCH, VEIN_CONNECTED);
        cursor(c, 123, 145, true);
        usleep(100000);
        VeinFrame image;
        assert(!vein_has_picture(c));
        assert(!vein_frame_begin(c, &image));
        vein_close(c);
        return 0;
    }
    Device phone = invite("Jo / Phone", true), laptop = invite("Jo / Laptop", true), view = invite("Lee / iPad", false);
    uint8_t a[32], b[32], d[32];
    plat_random(a, sizeof a);
    plat_random(b, sizeof b);
    plat_random(d, sizeof d);
    VeinClient *first = open_client(a, &phone, VEIN_CONNECT, VEIN_CONNECTED);
    assert(!vein_read_only(first));
    frame(first, 0x163d85);
    assert(!devices_accept(dir, &phone, d)); // a consumed code cannot enrol a second device
    vein_key(first, 31, true);
    usleep(30000);
    VeinClient *second = open_client(b, &laptop, VEIN_CONNECT, VEIN_BUSY);
    assert(vein_state(first) == VEIN_CONNECTED);
    vein_close(second);
    // Recover even if the client crashed before deleting the invitation.
    second = open_client(b, &laptop, VEIN_WATCH, VEIN_CONNECTED);
    assert(vein_read_only(second));
    frame(second, 0x163d85);
    cursor(second, 123, 145, true);
    observer_audio(first, second);
    VeinClient *guest = open_client(d, &view, VEIN_TAKE_OVER, VEIN_CONNECTED);
    assert(vein_read_only(guest));
    frame(guest, 0x163d85);
    cursor(guest, 123, 145, true);
    puts("pointer 99 211");
    cursor(guest, 99, 211, false);
    cursor(second, 99, 211, false);
    Device third = invite("Third viewer", false), overflow = invite("Waiting", false);
    uint8_t e[32], f[32];
    plat_random(e, sizeof e);
    plat_random(f, sizeof f);
    VeinClient *last = open_client(e, &third, VEIN_WATCH, VEIN_CONNECTED);
    frame(last, 0x163d85);
    cursor(last, 99, 211, true);
    VeinClient *waiting = open_client(f, &overflow, VEIN_WATCH, VEIN_FULL);
    vein_close(waiting);
    assert(devices_revoke(dir, third.id));
    expect(last, VEIN_REVOKED);
    vein_close(last);
    waiting = open_client(f, NULL, VEIN_WATCH, VEIN_CONNECTED);
    frame(waiting, 0x163d85);
    assert(devices_revoke(dir, overflow.id));
    expect(waiting, VEIN_REVOKED);
    vein_close(waiting);
    vein_key(guest, 32, true);
    vein_clip_send(second, 1, (const uint8_t *)"forbidden", 9);
    puts("copy");
    puts("frame af6126");
    frame(first, 0xaf6126);
    frame(second, 0xaf6126);
    frame(guest, 0xaf6126);
    uint32_t kind;
    uint8_t *buf;
    size_t n;
    assert(vein_clip_take(first, &kind, &buf, &n) && kind == 1 && n == 6 && !memcmp(buf, "sample", 6));
    free(buf);
    assert(!vein_clip_take(second, &kind, &buf, &n));
    assert(!vein_clip_take(guest, &kind, &buf, &n));
    // An observer that misses the first MODE must still get the complete
    // image, even if the display stays idle after changing resolution.
    puts("resize 507 365 59a183");
    picture(first, 507, 365, 0x59a183);
    picture(second, 507, 365, 0x59a183);
    picture(guest, 507, 365, 0x59a183);
    puts("frame af6126");
    frame(first, 0xaf6126);
    frame(second, 0xaf6126);
    frame(guest, 0xaf6126);
    vein_close(second);
    second = open_client(b, NULL, VEIN_TAKE_OVER, VEIN_CONNECTED);
    assert(!vein_read_only(second));
    expect(first, VEIN_MOVED);
    vein_close(first);
    puts("delayed"); // A slow clipboard read began under the old controller.
    frame(second, 0xaf6126);
    assert(!vein_clip_take(second, &kind, &buf, &n));
    assert(devices_revoke(dir, laptop.id));
    expect(second, VEIN_REVOKED);
    vein_close(second);
    assert(vein_read_only(guest));
    puts("frame 179762");
    frame(guest, 0x179762);
    vein_key(guest, 33, true);
    first = open_client(a, NULL, VEIN_CONNECT, VEIN_CONNECTED);
    frame(first, 0x179762);
    assert(devices_revoke(dir, view.id));
    expect(guest, VEIN_REVOKED);
    vein_close(guest);
    assert(vein_state(first) == VEIN_CONNECTED);
    vein_key(first, 34, true);
    usleep(50000);
    puts("pause");
    expect(first, VEIN_REVOKED);
    vein_close(first);
    Devices list;
    assert(devices_read(dir, &list) && list.count == 1);
    assert(list.items[0].id == phone.id && !list.items[0].expires && list.items[0].last_used);
    assert(!memcmp(list.items[0].key, a, 32));
    assert(devices_revoke(dir, 0));
    assert(devices_read(dir, &list) && list.legacy_disabled && list.count == 1);
    usleep(50000);
    return 0;
}
