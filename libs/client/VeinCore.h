// The Vein client without a window: one thread receives and decodes, the app draws and sends input.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct VeinClient VeinClient;

typedef enum {
    VEIN_CONNECTING = 0, VEIN_CONNECTED, VEIN_FAILED, VEIN_LOST, VEIN_BUSY,
    VEIN_MOVED, VEIN_REVOKED, VEIN_FULL, VEIN_INCOMPATIBLE
} VeinState;
typedef enum { VEIN_CONNECT, VEIN_WATCH, VEIN_TAKE_OVER } VeinIntent;
typedef enum { VEIN_WAITING, VEIN_ADDRESS, VEIN_NETWORK, VEIN_NO_REPLY, VEIN_UNVERIFIED } VeinProblem;

// The screen is exact pixels, with video on top of the tiles that `video_tiles` marks.
typedef struct {
    const uint8_t *pixels; // BGRA, width * 4 bytes a row
    uint32_t width, height;
    uint32_t x0, y0, x1, y1; // changed area, may be empty
    const uint8_t *video_tiles; // 1 for each 16x16 tile that shows video
    uint32_t cols, rows, video_count;
    void *video; // CVPixelBufferRef, full-range BT.709 NV12, or NULL
} VeinFrame;

typedef struct {
    uint32_t input_us;  // last input round trip
    uint32_t decode_us; // time to decode a picture
    uint64_t bytes;     // received
    uint32_t sound_ms;  // sound waiting to play, 0 when it is silent
    uint32_t stalls;    // times the sound ran dry
    bool server;        // the fields below are filled in
    // From the server, as totals.
    uint64_t now_us, guest_frames, sent, tile_bytes, video_bytes, tiles, video_tiles, pictures, packets, lost;
    uint32_t rtt_us, min_rtt_us, video_rate, encode_us, video_now, lossy_now, total_tiles;
} VeinStats;

VeinClient *vein_open(const char *host, uint16_t port, const uint8_t key[32], bool sound, bool clipboard);
// For a new invitation, persist a random new device key before calling. Keep
// both until vein_claimed is true, including across a lost first response.
VeinClient *vein_open_device(const char *host, uint16_t port, const uint8_t key[32], const uint8_t *invite,
                             VeinIntent intent, bool sound, bool clipboard);
bool vein_claimed(VeinClient *c);
bool vein_read_only(VeinClient *c);
void vein_server_version(VeinClient *c, char *out, size_t size);
// Sends a best-effort goodbye without waiting for the receive thread to
// finish. The thread retries and frees everything; do not use `c` again.
void vein_close(VeinClient *c);
VeinState vein_state(VeinClient *c);
VeinProblem vein_problem(VeinClient *c);
VeinStats vein_stats(VeinClient *c);

// False at startup and after a mode change until real pixels arrive.
bool vein_has_picture(VeinClient *c);
// Returns true with the frame locked when there is something new to draw.
// Unlock with vein_frame_end after copying it, or vein_frame_retry on failure.
bool vein_frame_begin(VeinClient *c, VeinFrame *out);
void vein_frame_end(VeinClient *c);
void vein_frame_retry(VeinClient *c);
// Returns true when the pointer image changed. `bgra` holds 64 * 64 * 4 bytes.
bool vein_cursor(VeinClient *c, uint8_t *bgra, int *hot_x, int *hot_y, bool *visible);
// Observers follow the host's pointer, in guest pixels, independently of their own.
bool vein_cursor_position(VeinClient *c, int32_t *x, int32_t *y);

// Fills `frames` frames of 48 kHz sound. For the sound hardware's thread: it does not block.
void vein_sound(VeinClient *c, float *left, float *right, uint32_t frames);
// The clipboard. Kinds: 1 is UTF-8 text, 2 is PNG. vein_clip_take returns true when the guest copied something new; free(data).
void vein_clip_send(VeinClient *c, uint32_t kind, const uint8_t *data, size_t len);
bool vein_clip_busy(VeinClient *c); // the last one sent has not all arrived
bool vein_clip_take(VeinClient *c, uint32_t *kind, uint8_t **data, size_t *len);

void vein_key(VeinClient *c, uint16_t code, bool down);
void vein_pointer(VeinClient *c, int32_t x, int32_t y); // 0 to 32767
void vein_button(VeinClient *c, uint16_t code, bool down);
void vein_wheel(VeinClient *c, int right, int up); // 120 a notch

// Crypto.swift implements these with CryptoKit.
void vc_keypair(uint8_t *secret, uint8_t *pub);
bool vc_derive(const uint8_t *secret, const uint8_t *peer, const uint8_t *psk, const uint8_t *client_pub, const uint8_t *server_pub, uint8_t *out64);
void vc_hmac(const uint8_t *key, const uint8_t *msg, size_t len, uint8_t *out32);
bool vc_equal(const uint8_t *a, const uint8_t *b, size_t len);
void *vc_key_new(const uint8_t *key32);
void vc_key_free(void *key);
// In place, with a 12-byte nonce and a 16-byte tag.
bool vc_seal(const void *key, const uint8_t *nonce, const uint8_t *aad, size_t aad_len, uint8_t *data, size_t len, uint8_t *tag);
bool vc_open(const void *key, const uint8_t *nonce, const uint8_t *aad, size_t aad_len, uint8_t *data, size_t len, const uint8_t *tag);
