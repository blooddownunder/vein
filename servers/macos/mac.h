// The Mac's desktop as a source for the Vein server. The app in app/ is the window around it.
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool running; // listener started
    bool allowed; // owner allows connections
    bool connected;
    char client[112];
    char error[256];
} MacShare;

// Starts to listen. False puts a reason in the status.
bool mac_share_start(const uint8_t key[32], uint16_t port, bool stats);
MacShare mac_share_status(void);
void mac_share_allow(bool on);
// 0 is the main screen.
void mac_share_display(uint32_t id);

typedef struct {
    uint64_t id, expires, last_used;
    bool control;
    char name[64];
} MacDevice;
int mac_devices(MacDevice *out, int capacity);
uint64_t mac_invite(const char *name, bool control, char token[65]);
uint64_t mac_pending(uint64_t id); // expiry, or zero after claim, expiry or revocation
bool mac_revoke(uint64_t id);

// For the other files here.
void mac_screen_error(const char *text);
