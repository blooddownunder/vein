// The Mac's desktop as a source for the Vein server. The app in app/ is the window around it.
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool running;
    bool connected;
    char client[64];
    char error[256];
} MacShare;

// Starts to listen. False puts a reason in the status.
bool mac_share_start(const uint8_t key[32], uint16_t port, bool stats);
MacShare mac_share_status(void);
void mac_share_allow(bool on);
// 0 is the main screen.
void mac_share_display(uint32_t id);

// For the other files here.
void mac_screen_error(const char *text);
