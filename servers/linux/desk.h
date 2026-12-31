// The Linux desktop as a source for the Vein server.
#pragma once
#include "server.h"

typedef struct {
    const char *name;
    // Returns false with a reason when this desktop cannot work this way.
    bool (*start)(const char *output, char *why, size_t why_len);
    void (*input)(const WireEvent *e);
    void (*release)(void);
    void (*clip)(uint32_t kind, uint8_t *data, uint32_t len);
    void (*connected)(bool on);
    void (*taken)(void);
} Desk;

// Hyprland, Sway, COSMIC and others with ext-image-copy-capture.
extern const Desk desk_wayland;
// GNOME, KDE and others with the RemoteDesktop portal. The first start asks the person at the desk.
extern const Desk desk_portal;

// The portal prompts asynchronously. Distinguish a bound UDP socket from
// permission to show the desktop and use the keyboard.
void portal_status(const char *state);

#define APP_ID "dev.veinremote.Server"

// The mark on a clipboard that came from a client, so that it does not go back.
#define OURS "application/x-vein"

typedef struct {
    uint32_t kind, len;
    uint8_t *data;
} Clip;

// Both close `fd`, on a thread of their own, because the program at the other end can be slow.
void pipe_read(int fd, uint32_t kind, uint32_t session);                                        // to the client's clipboard
void pipe_write(int fd, const uint8_t *data, uint32_t len, void (*done)(uint32_t, bool), uint32_t id); // copies `data`

// ~/.config/NAME, and makes the folders above it.
bool config_path(char *out, size_t n, const char *name);

void sound_start(void);
void sound_on(bool on);
