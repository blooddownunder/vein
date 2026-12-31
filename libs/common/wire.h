// Vein wire format, version 1. Little-endian. See docs/PROTOCOL.md.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VEIN_VERSION 1
#define VEIN_PORT 4900
#define VEIN_KEY 32
#define VEIN_TAG 16

enum {
    // Handshake, authenticated with the pre-shared key.
    MSG_HELLO = 1,
    MSG_WELCOME = 2,
    // Server to client, sealed.
    MSG_TILES = 16,
    MSG_FRAME = 17,
    MSG_MODE = 18,
    MSG_CURSOR = 19,
    MSG_CURSOR_POS = 20,
    MSG_INPUT_ACK = 21,
    MSG_VIDEO = 22,
    MSG_STATS = 23,
    MSG_AUDIO = 24,
    // Both ways, sealed.
    MSG_CLIP = 25,
    MSG_CLIP_ACK = 26,
    MSG_ACCESS = 27, // sealed session result for clients with CAP_ACCESS
    // Client to server, sealed.
    MSG_READY = 32,
    MSG_ACK = 33,
    MSG_INPUT = 34,
    MSG_BYE = 35,
    // The client's decoder needs a key picture.
    MSG_KEY = 36,
};

// Precedes every sealed body and is its associated data.
typedef struct __attribute__((packed)) {
    uint8_t type;
    uint8_t version;
    // number - floor, saturating. The receiver stops reporting packets below the floor.
    uint16_t age;
    uint32_t session;
    uint64_t number;
} WireHead;

typedef struct __attribute__((packed)) {
    uint8_t type;
    uint8_t version;
    uint16_t mtu;
    uint8_t pub[32];
    uint8_t mac[32];
} WireHello;

typedef struct __attribute__((packed)) {
    uint8_t type;
    uint8_t version;
    uint16_t zero; // bit 0: supports managed READY, BUSY, and explicit takeover
    uint32_t session;
    uint8_t pub[32];
    uint8_t mac[32];
} WireWelcome;
#define WELCOME_ACCESS 1

// Body of READY. An empty body asks for nothing optional.
enum {
    CAP_VIDEO = 1, CAP_STATS = 2, CAP_AUDIO = 4, CAP_CLIP = 8,
    CAP_ACCESS = 16, CAP_VIEW = 32, CAP_TAKE = 64
};
typedef struct __attribute__((packed)) {
    uint32_t caps;
} WireReady;

// Sent only when authenticating with a short-lived, single-use invitation.
// The new key is generated and saved by the client before sending READY.
typedef struct __attribute__((packed)) {
    uint32_t caps;
    uint8_t key[VEIN_KEY];
} WireClaim;

enum {
    ACCESS_CONTROL = 1, ACCESS_VIEW, ACCESS_BUSY, ACCESS_FULL, ACCESS_MOVED, ACCESS_REVOKED
};
typedef struct __attribute__((packed)) {
    uint32_t state;
    char version[16];
} WireAccess;

// One part of a video picture. The parts of a picture, joined, are WireVideoHead, the tile mask
// and an HEVC access unit in Annex B form.
typedef struct __attribute__((packed)) {
    uint32_t picture; // counts from 1 in each session
    uint16_t part, parts;
} WireVideo;

typedef struct __attribute__((packed)) {
    // The last packet number given out before the picture was taken. Tile records after it are newer.
    uint64_t asof;
    uint32_t mode_id;
    uint16_t cols, rows;
    uint32_t key;
    // Bytes of mask: one bit per tile, set where the picture shows. 0 repeats the last mask.
    uint32_t mask;
} WireVideoHead;

// Totals since the server started, about four times a second.
typedef struct __attribute__((packed)) {
    uint64_t now_us;
    uint64_t flushes;      // times the guest drew
    uint64_t bytes, tile_bytes, video_bytes;
    uint64_t tiles;        // tiles sent as records
    uint64_t video_tiles;  // tiles shown by pictures
    uint64_t pictures;
    uint64_t packets, lost;
    uint32_t rtt_us, min_rtt_us, window;
    uint32_t video_rate;   // bits per second the video may use
    uint32_t video_us;     // time to encode a picture
    uint32_t mask, lossy, total; // tiles now in video, tiles now inexact, and all
} WireStats;

// 5 ms of sound: 16-bit stereo at 48 kHz. Repeated copies have the same number.
#define AUDIO_RATE 48000
#define AUDIO_FRAMES 240
enum { AUDIO_END = 1 }; // silence follows, and nothing is sent until it ends
typedef struct __attribute__((packed)) {
    uint32_t number; // counts from 1
    uint32_t flags;
    int16_t pcm[AUDIO_FRAMES * 2];
} WireAudio;

// One part of a clipboard. The receiver takes parts in order and answers each with WireClipAck.
#define CLIP_PART 1200
#define CLIP_MAX (32u << 20)
enum { CLIP_TEXT = 1, CLIP_PNG = 2 };
typedef struct __attribute__((packed)) {
    uint32_t id; // grows with each new clipboard
    uint32_t kind, len, offset;
} WireClip;
typedef struct __attribute__((packed)) {
    uint32_t id, next; // the offset wanted next
} WireClipAck;

typedef struct __attribute__((packed)) {
    uint32_t frame;
    // 1 when every changed tile up to this frame has been sent.
    uint32_t complete;
    uint32_t encode_us;
    uint64_t flush_us;
} WireFrame;

typedef struct __attribute__((packed)) {
    uint32_t id;
    uint16_t width, height;
    uint32_t refresh_mhz;
} WireMode;

#define CURSOR_SIDE 64
#define CURSOR_BYTES (CURSOR_SIDE * CURSOR_SIDE * 4)
#define CURSOR_CHUNK 1024
typedef struct __attribute__((packed)) {
    uint32_t id;
    uint16_t hot_x, hot_y;
    uint16_t offset;
    uint16_t visible;
    uint8_t bgra[CURSOR_CHUNK];
} WireCursor;

typedef struct __attribute__((packed)) {
    int32_t x, y;
} WireCursorPos;

#define ACK_WORDS 64
typedef struct __attribute__((packed)) {
    uint64_t base;
    uint64_t largest;
    uint32_t mode_id;
    uint32_t cursor_id;
    uint32_t words;
    uint64_t bits[ACK_WORDS];
} WireAck;

enum { DEV_KEYBOARD = 0, DEV_TABLET = 1, DEV_COUNT = 2 };

// A Linux evdev event.
typedef struct __attribute__((packed)) {
    uint16_t dev;
    uint16_t type;
    uint16_t code;
    uint16_t zero;
    int32_t value;
} WireEvent;

#define INPUT_MAX 64
typedef struct __attribute__((packed)) {
    // Sequence number of events[0].
    uint32_t first;
    uint32_t count;
    WireEvent events[INPUT_MAX];
} WireInput;

typedef struct __attribute__((packed)) {
    uint32_t next;
} WireInputAck;

uint64_t now_us(void);
