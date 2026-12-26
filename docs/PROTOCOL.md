# Vein protocol, version 1

UDP, one port, little-endian. The structures are in `libs/common/wire.h`.

## Handshake

| Step | Packet | Contents |
|---|---|---|
| 1 | HELLO, client | version, MTU, X25519 public key, HMAC-SHA256 with the pre-shared key |
| 2 | WELCOME, server | session id, X25519 public key, HMAC that also covers the client key |
| 3 | READY, client | first sealed packet; it opens the session. Its body lists what the client can take: video, statistics, sound, clipboard. An empty body means neither |

Keys: HKDF-SHA256 over the X25519 secret and the pre-shared key, with both public keys as salt. Each direction has its own key. The server does not answer a HELLO with a bad HMAC.

## Sealed packets

A 16-byte header (type, version, age, session, packet number), the body, and a 16-byte AES-256-GCM tag. The header is authenticated. The packet number is the nonce and never repeats. `age` is the distance to the oldest packet the server still tracks.

| Type | From | Purpose |
|---|---|---|
| TILES | server | tile records |
| FRAME | server | ends a pass; says if every change was sent |
| MODE | server | screen size; sent again until acknowledged |
| CURSOR, CURSOR_POS | server | pointer image, drawn by the client; position |
| ACK | client | bitmap of received packets, current mode and cursor |
| INPUT | client | all unacknowledged evdev events, in order |
| INPUT_ACK | server | next expected event; also the keep-alive |
| VIDEO | server | one part of a video picture |
| STATS | server | running totals, four times a second |
| AUDIO | server | 5 ms of sound |
| CLIP | both | one part of a clipboard |
| CLIP_ACK | both | the offset wanted next |
| KEY | client | the decoder needs a key picture |
| BYE | client | ends the session |

## Tiles

The screen is cut into 16x16 tiles. A record is a tile index, a mode and a body. It is at most 771 bytes and never crosses a packet.

| Mode | Body | Exact |
|---|---|---|
| SOLID | colour and run length | yes |
| PAL1, PAL2, PAL4 | 2, 4 or 16 colours and index bit planes | yes |
| PLANE | vertical prediction, green removed from red and blue, residual bit planes | yes |
| RAW | 768 bytes | yes |
| BC1 | 128 bytes | no |
| COARSE | PLANE on 6-bit channels | no |

The client keeps the packet number last applied to each tile and ignores older records.

## Video

A picture is an HEVC access unit (full-range BT.709, 4:2:0) at the size of the screen. Its parts, joined, are a head, a mask and the access unit. The mask has one bit per tile, set where the picture shows; the rest of the picture is not used. An empty mask repeats the last one.

`asof` in the head is the last packet number given out before the server took the picture. A tile shows whichever is newer: the picture, if the tile's last record is not after `asof`, or else the record.

Pictures build on each other, so the client decodes them in order. A lost part is sent again in a new packet. If the decoder fails, the client sends KEY and waits for a key picture. At most 8 pictures are on their way at once.

## Sound

16-bit stereo at 48 kHz, 240 frames a packet, numbered from 1. The desktop and VM servers send each twice, 10 ms apart. The NanoKVM server sends one copy and uses the ACK bitmap to resend missing packets. The client discards duplicates by audio number. After 200 ms of silence the server marks a packet END and sends nothing until sound returns.

## Clipboard

One clipboard at a time in each direction, as text (UTF-8) or PNG. Parts of 1200 bytes go in order, at most 64 without an answer. The receiver answers each with the offset it wants next. After 60 ms without progress the sender goes back to that offset. A higher id replaces the transfer.

## Loss and rate

- A packet is lost when one sent at least 600 us later has arrived, or after a timeout. Its tiles are marked, and the next pass sends their current pixels.
- The send window grows while it is the limit. It shrinks on loss, or when round-trip time rises 4 ms above its minimum.
- A pass starts only when the window has room, so frames are skipped at the source and never queued.
