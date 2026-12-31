// The Vein server without a screen of its own: sessions, encoding, video, loss repair, sound and clipboard.
// A source (QEMU, or the desktop of Windows, macOS or Linux) shows it pixels and takes the input.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "wire.h"

#define SERVER_MAX_DIM 8192

typedef struct {
    uint8_t psk[VEIN_KEY];
    const char *devices;    // private directory of paired devices, NULL for a legacy-only host
    const char *host;       // address to listen on, NULL for all
    int port;
    uint32_t hz;            // told to the client
    int workers;            // extra encoder threads, -1 for as many as suit this machine
    int lossy;              // -1 auto, 0 off, 1 on
    bool stats;             // print rates every second
    bool video_off;
    bool paused;            // wait for local screen sharing permission before accepting clients
    const char *video_node; // Linux: render node, NULL for the first that works
    uint32_t video_rate;    // most bits per second for video, 0 for a limit by picture size

    // All of these run with the server locked: be quick, and do not call back except where it says so.
    void (*input)(const WireEvent *e);
    void (*input_release)(void); // the client is gone: let go of every key and button
    // A clipboard from the client, whole. Takes `data`, from malloc.
    void (*clip)(uint32_t kind, uint8_t *data, uint32_t len);
    // Around each look at the screen. When `taken` runs, everything damaged before `taking` is on its way or
    // noted for a later pass. It returns when it wants to run again: 0 for now, UINT64_MAX for not on its account.
    void (*taking)(void);
    uint64_t (*taken)(uint64_t now);
    // Reports every change to the audience. Keep capture running across
    // handovers; on is false only after the last session ends.
    void (*connected)(bool on, const char *who);
} ServerConfig;

// Opens the socket and starts the threads. Returns false with a reason in `why`.
bool server_start(const ServerConfig *c, char *why, size_t why_len);
// Lets clients in, or keeps them out and ends all sessions.
void server_allow(bool on);
// During a local display change keep existing sessions alive but stop
// capture and block new connections, input and clipboard until server_allow.
void server_suspend(void);
void server_say(const char *f, ...) __attribute__((format(printf, 1, 2)));
// Snapshot when a clipboard change begins, on any thread. Zero when no
// controller has a clipboard. Discard delayed results after a handover.
uint32_t server_clip_session(void);

// The calls below need the lock.
void server_lock(void);
void server_unlock(void);
// Waits until no pass reads the pixels. May release the lock while it waits.
void server_idle(void);
// Shows BGRX pixels, which must stay valid until another call. NULL shows nothing, and waits for a pass to end.
void server_screen(const uint8_t *px, uint32_t w, uint32_t h, uint32_t stride);
void server_damage(uint32_t x, uint32_t y, uint32_t w, uint32_t h);
// A frame is ready, with the damage since the last one.
void server_frame(void);
// 64x64 BGRA with premultiplied alpha, or NULL to hide the pointer.
void server_cursor(const uint8_t *bgra, uint32_t hot_x, uint32_t hot_y);
void server_cursor_at(int32_t x, int32_t y);
// The clipboard of the shared system changed.
void server_clip(uint32_t session, uint32_t kind, const uint8_t *data, uint32_t len);
// The last whole clipboard from the client, or NULL.
const uint8_t *server_clip_last(uint32_t *kind, uint32_t *len);

// Takes 5 ms of sound, or NULL when it stopped. Call without the lock.
void server_sound(const int16_t *pcm, uint32_t flags);
// For asynchronous capture, record the generation when starting a buffer.
// Never combine samples from different generations, even on a fast reconnect.
uint32_t server_media_generation(void);
void server_sound_for(uint32_t generation, const int16_t *pcm, uint32_t flags);
