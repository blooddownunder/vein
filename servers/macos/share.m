// Puts the Mac's screen, input, sound and clipboard behind the Vein server.
#import <Foundation/Foundation.h>
#include <pthread.h>
#include "server.h"
#include "mac_clip.h"
#include "mac_input.h"
#include "mac.h"
#include "screen.h"
#include "devices.h"

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t gate = PTHREAD_MUTEX_INITIALIZER;
static MacShare now;

static NSString *directory(void) {
    NSFileManager *fm = NSFileManager.defaultManager;
    NSURL *base = [fm URLForDirectory:NSApplicationSupportDirectory inDomain:NSUserDomainMask appropriateForURL:nil create:YES error:nil];
    NSURL *dir = [base URLByAppendingPathComponent:@"co.upcastr.vein.server/Devices" isDirectory:YES];
    if (!dir || ![fm createDirectoryAtURL:dir withIntermediateDirectories:YES attributes:@{NSFilePosixPermissions: @0700} error:nil]) return nil;
    return dir.path;
}

int mac_devices(MacDevice *out, int capacity) {
    Devices d;
    if (capacity < DEVICE_LIMIT + 1 || !devices_read(directory().fileSystemRepresentation, &d)) return -1;
    int n = 0;
    if (!d.legacy_disabled) out[n++] = (MacDevice){.control = true, .name = "Legacy shared key"};
    for (size_t i = 0; i < d.count; i++) {
        const Device *p = &d.items[i];
        out[n] = (MacDevice){.id = p->id, .expires = p->expires, .last_used = p->last_used, .control = p->control};
        memcpy(out[n++].name, p->name, DEVICE_NAME);
    }
    return n;
}

uint64_t mac_invite(const char *name, bool control, char token[65]) {
    Device d;
    MacShare status = mac_share_status();
    if (!status.allowed || status.connected || !devices_invite(directory().fileSystemRepresentation, name, control, &d)) return 0;
    devices_hex(token, d.key);
    return d.id;
}

uint64_t mac_pending(uint64_t id) {
    Devices all;
    MacShare status = mac_share_status();
    if (!id || !status.allowed || status.connected || !devices_read(directory().fileSystemRepresentation, &all)) return 0;
    for (size_t i = 0; i < all.count; i++)
        if (all.items[i].id == id) return all.items[i].expires;
    return 0;
}

bool mac_revoke(uint64_t id) {
    return devices_revoke(directory().fileSystemRepresentation, id);
}

static void connected(bool on, const char *who) {
    pthread_mutex_lock(&mu);
    now.connected = on;
    snprintf(now.client, sizeof now.client, "%s", who && !strncmp(who, "::ffff:", 7) ? who + 7 : who ? who : "");
    pthread_mutex_unlock(&mu);
    mac_screen_on(on);
    mac_clip_on(server_clip_session());
}

void mac_screen_error(const char *text) {
    pthread_mutex_lock(&mu);
    snprintf(now.error, sizeof now.error, "%s", text);
    pthread_mutex_unlock(&mu);
}

void mac_share_allow(bool on) {
    // server_allow can call connected(), which also takes mu.
    pthread_mutex_lock(&gate);
    server_allow(on);
    pthread_mutex_lock(&mu);
    now.allowed = on;
    if (!on) now.error[0] = 0;
    pthread_mutex_unlock(&mu);
    pthread_mutex_unlock(&gate);
}
void mac_share_display(uint32_t id) { mac_screen_display(id); }

MacShare mac_share_status(void) {
    pthread_mutex_lock(&mu);
    MacShare s = now;
    pthread_mutex_unlock(&mu);
    return s;
}

bool mac_share_start(const uint8_t key[32], uint16_t port, bool stats) {
    static bool once;
    if (once) return now.running;
    NSString *dir = directory();
    if (!dir) {
        mac_screen_error("Cannot create a private pairing folder in Application Support.");
        return false;
    }
    once = true;
    mac_input_start();
    mac_screen_start();
    ServerConfig c = {.devices = dir.fileSystemRepresentation, .port = port, .hz = 60, .workers = -1, .lossy = -1, .stats = stats, .input = mac_input, .input_release = mac_input_release,
                      .clip = mac_clip_put, .connected = connected};
    memcpy(c.psk, key, 32);
    char why[256] = "";
    bool ok = server_start(&c, why, sizeof why);
    pthread_mutex_lock(&mu);
    now.running = now.allowed = ok;
    if (!ok) snprintf(now.error, sizeof now.error, "%s", why);
    pthread_mutex_unlock(&mu);
    return ok;
}
