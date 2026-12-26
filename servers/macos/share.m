// Puts the Mac's screen, input, sound and clipboard behind the Vein server.
#import <Foundation/Foundation.h>
#include <pthread.h>
#include "server.h"
#include "mac_clip.h"
#include "mac_input.h"
#include "mac.h"
#include "screen.h"

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static MacShare now;

static void connected(bool on, const char *who) {
    pthread_mutex_lock(&mu);
    now.connected = on;
    snprintf(now.client, sizeof now.client, "%s", who && !strncmp(who, "::ffff:", 7) ? who + 7 : who ? who : "");
    pthread_mutex_unlock(&mu);
    mac_screen_on(on);
    mac_clip_on(on);
}

void mac_screen_error(const char *text) {
    pthread_mutex_lock(&mu);
    snprintf(now.error, sizeof now.error, "%s", text);
    pthread_mutex_unlock(&mu);
}

void mac_share_allow(bool on) { server_allow(on); }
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
    once = true;
    mac_input_start();
    mac_screen_start();
    mac_clip_start();
    ServerConfig c = {.port = port, .hz = 60, .workers = -1, .lossy = -1, .stats = stats, .input = mac_input, .input_release = mac_input_release,
                      .clip = mac_clip_put, .connected = connected};
    memcpy(c.psk, key, 32);
    char why[256] = "";
    bool ok = server_start(&c, why, sizeof why);
    pthread_mutex_lock(&mu);
    now.running = ok;
    if (!ok) snprintf(now.error, sizeof now.error, "%s", why);
    pthread_mutex_unlock(&mu);
    return ok;
}
