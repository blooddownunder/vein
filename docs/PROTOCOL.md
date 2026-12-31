# Vein protocol, version 1

UDP, one port, little-endian. The structures are in `libs/common/wire.h`.

## Handshake

| Step | Packet | Contents |
|---|---|---|
| 1 | HELLO, client | version, MTU, X25519 public key, HMAC-SHA256 with the pre-shared key |
| 2 | WELCOME, server | session id, X25519 public key, HMAC that also covers the client key |
| 3 | READY, client | first sealed packet; requests a session. Flags select optional video, statistics, sound, clipboard and access features. An empty body requests no extensions |

Keys: HKDF-SHA256 over the X25519 secret and the pre-shared key, with both public keys as salt. Each direction has its own key. The server does not answer a HELLO with a bad HMAC.

### Pairing and sharing in 0.2.0

Version 1 keeps the original HELLO and WELCOME sizes. Bit 0 of the reserved WELCOME field (`WELCOME_ACCESS`) advertises managed sessions. Clients require it for invitations, watching and takeover. A legacy shared key works for ordinary connections until the administrator disables it.

- A private invitation is a `vein://HOST:PORT` URL with `name`, `invite` (32 bytes in hexadecimal) and `role` (`view` or `control`). IPv6 literals use brackets. NanoKVM also sets `video=hevc`. Legacy URLs carry `key` in place of `invite`. The role in a link is a hint; the server holds the permission ceiling.
- Each invitation works once within five minutes. A client durably stores a fresh device key and the invitation before claiming it. The first READY under the invitation is `WireClaim`: four bytes of flags, including `CAP_ACCESS`, then the new 32-byte key. The server replaces the invitation atomically, even if the requested session is busy or full. Normal reconnects send only `WireReady` (four bytes).
- Keep both credentials until an authenticated result confirms enrollment. If interrupted, retry with the saved credentials; either the invitation is still pending or the device key has taken its place. For a name with several IPv4 or IPv6 addresses, try both credentials per address within the connection timeout. Send READY only after authenticating WELCOME. The server checks the device record again at admission and during each session.
- With `CAP_ACCESS` (16), a normal connection asks for control. `CAP_VIEW` (32) requests read-only access; `CAP_TAKE` (64) requests an explicit transfer of control. A view-only credential always gets a viewer slot. No viewer can send input or exchange clipboard data. Automatic retries never request takeover.
- `ACCESS` (27) carries a 32-bit result and a 16-byte server release string. Results: control (1), view (2), busy (3), full (4), control moved (5), revoked (6). Busy and full end that attempt. A transfer ends the old controller's session; they may reconnect to watch. A revoked credential cannot start another session.
- Each display has room for 32 devices and pending invitations together. One device can control it and three others can watch. Desktops and VMs share the encoded tile stream, with separate session keys, acknowledgements and loss reports. A viewer acknowledges MODE before receiving tiles. Joining forces a complete tile refresh. HEVC can resume on a fresh solo connection. NanoKVM instead shares one hardware HEVC capture among the sessions.

Discovery uses `_vein._udp` over DNS-SD. The SRV record gives the host and port. Optional TXT fields are `version` and `address`, a numeric IP for a display bound to one address. The announcement contains no credentials. Never change a saved endpoint based on an announcement. The user confirms the address in the invitation.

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
| ACCESS | server | managed session result and server version |
| KEY | client | the decoder needs a key picture |
| BYE | client | ends the session |

## Input and handover

INPUT carries the first event number and an ordered sequence of events. INPUT_ACK gives the next number expected. Native clients reserve queue space for releases of held keys and buttons, and keep pointer coordinates together with their synchronisation event. The server releases held input when control ends. An explicit transfer can keep the display streaming to viewers throughout the change.

The Apple client sends BYE immediately on closing a connected session and the receive thread repeats it. This lets a quick reopen release its previous controller slot. If a controller is still present, the normal connection receives busy and the user decides whether to take over.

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

The client keeps the packet number last applied to each tile and ignores older records. A new MODE invalidates the previous picture. Only received pixels or a decoded picture count as a display; mode and cursor packets alone leave the waiting screen in place. Clients can show received tiles even when the final FRAME is lost. Cursor shape is independent of mode: keep the last complete shape until a newer one is ready. Servers repeat pointer positions so that a viewer can recover a lost move on a still desktop.

## Video

A picture is an HEVC access unit (full-range BT.709, 4:2:0) at the size of the screen. Its parts, joined, are a head, a mask and the access unit. The mask has one bit per tile, set where the picture shows; the rest of the picture is not used. An empty mask repeats the last one.

`asof` in the head is the last packet number given out before the server took the picture. A tile shows whichever is newer: the picture, if the tile's last record is not after `asof`, or else the record.

Pictures build on each other, so the client decodes them in order. A lost part can be sent again in a new packet. A complete key picture with a full mask can bridge a gap. A mode change discards partial pictures and requires a new key picture, whether the server continues numbering or restarts at 1. The native client matches asynchronous decoder callbacks to local submission numbers so late results cannot overwrite the new display.

For HDMI, the native and browser clients retry KEY every 200 ms when the initial picture is missing, reassembly stalls or decoding fails. This also works when no more packets of video arrive. The browser buffers up to eight pictures. The native client limits total fragment storage to 32,768 parts.

## Sound

16-bit stereo at 48 kHz, 240 frames a packet, numbered from 1. The desktop and VM servers send each twice, 10 ms apart. The NanoKVM server sends one copy and uses the ACK bitmap to resend missing packets. The client discards duplicates by audio number. After 200 ms of silence the server marks a packet END and sends nothing until sound returns. An Apple listener joining mid-stream starts buffering at the first packet received. The playout target adapts between 40 and 200 ms; END also allows a short alert to play before the buffer fills.

## Clipboard

One clipboard at a time in each direction, as text (UTF-8) or PNG. Parts of 1200 bytes go in order, at most 64 without an answer. The receiver answers each with the offset it wants next. After 60 ms without progress the sender goes back to that offset. A higher id replaces the transfer. Clipboard transfers belong to the controller session that started them. Discard pending transfers and delayed platform callbacks when that session ends or sharing is suspended.

## Loss and rate

- A packet is lost when one sent at least 600 us later has arrived, or after a timeout. Its tiles are marked, and the next pass sends their current pixels.
- The send window grows while it is the limit. It shrinks on loss, or when round-trip time rises 4 ms above its minimum.
- A pass starts only when the window has room, so frames are skipped at the source and never queued.
