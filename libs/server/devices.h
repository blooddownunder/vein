// Local pairing store. Only the sharing account (or an administrator) may manage it.
#pragma once
#include "wire.h"

#define DEVICE_LIMIT 32
#define DEVICE_NAME 64
#define INVITE_SECONDS 300

typedef struct {
    uint64_t id, expires, last_used;
    bool control;
    char name[DEVICE_NAME];
    uint8_t key[VEIN_KEY];
} Device;

typedef struct {
    bool legacy_disabled;
    size_t count;
    Device items[DEVICE_LIMIT];
} Devices;

bool devices_read(const char *dir, Devices *out);
bool devices_invite(const char *dir, const char *name, bool control, Device *out);
bool devices_revoke(const char *dir, uint64_t id); // zero disables the old shared key
// Verify the credential again under the writer lock. A claim replaces an invitation
// with the permanent key the client has already saved. No other operation changes it.
bool devices_accept(const char *dir, Device *device, const uint8_t *claim);
bool devices_current(const Devices *all, const Device *device);
void devices_hex(char hex[65], const uint8_t key[VEIN_KEY]);
// Management commands for the local console. Invitation secrets go only to stdout.
int devices_command(const char *dir, const char *cmd, const char *arg, bool control);
