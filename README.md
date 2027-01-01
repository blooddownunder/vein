# Vein Remote

Vein is a fast remote display from [Blood Down Under](https://blooddownunder.dev/vein/). Share a VM, a desktop or the HDMI output of a computer connected to a NanoKVM. The codec and embedded server core are written in [Blood](https://github.com/anomalyco/blood). The Apple apps use Swift.

**Status: preview.** Use it on networks you trust: the encryption handshake has had no outside review yet. What is tested and what is not: [docs/STATUS.md](docs/STATUS.md).

## Quick start

Start with [downloads and setup](https://blooddownunder.dev/vein/#downloads) or the [published releases](https://github.com/blooddownunder/vein/releases). Check the version first. The instructions below are for **0.2.0**. The 0.1.1 packages use a shared key and have [their own instructions](https://github.com/blooddownunder/vein/tree/v0.1.1).

1. **Share a screen.** Install the [Windows service](servers/windows), [Linux desktop package](servers/linux) or [Mac menu bar app](servers/macos). For a VM, install on the [Proxmox or libvirt host](servers/qemu). For an HDMI and USB connection, install on the [NanoKVM 2.5.4 board](servers/nanokvm).
2. **Invite one device.** Give it a name and choose **Control** or **View only**. On [iPhone](clients/ios), scan the QR code. On a [Mac](clients/macos) or in the [Windows or Linux browser viewer](clients/web), paste the private invitation link. Confirm the address and connect within five minutes.
3. **Connect again.** Tap or click the saved computer. Each phone and laptop needs its own invitation. A second controller can watch or explicitly **Take over**. You can revoke each device separately on the sharing computer.

On Linux, download `vein-setup.sh`, check it against the release's `SHA256SUMS.txt` and choose **one** command:

```sh
bash vein-setup.sh viewer       # connect from this computer
bash vein-setup.sh desktop      # also share this Wayland desktop
bash vein-setup.sh vm 104       # on a VM host; substitute the VM number or name
```

For [NanoKVM](servers/nanokvm), review the board requirements and backup steps before running `bash vein-nanokvm-setup.sh root@BOARD`. Both scripts verify the package before installing it. For offline setup, put the matching package beside the script.

## What is here

| Folder | What |
|---|---|
| [`servers/qemu`](servers/qemu) | Display for QEMU VMs on Proxmox VE and libvirt, with nothing to install in the guest |
| [`servers/windows`](servers/windows) | Shares a Windows PC |
| [`servers/linux`](servers/linux) | Shares a Linux desktop: Hyprland, Sway, GNOME, KDE Plasma |
| [`servers/macos`](servers/macos) | Shares a Mac |
| [`servers/nanokvm`](servers/nanokvm) | Shares HDMI from an SG2002 NanoKVM with USB keyboard, mouse and optional stereo sound |
| [`clients/ios`](clients/ios) | iPhone app |
| [`clients/macos`](clients/macos) | Mac app |
| [`clients/web`](clients/web) | Browser viewer, local UDP helper and WebAssembly decoder |
| [`clients/cli`](clients/cli) | Command-line client for Linux and Mac |
| `libs/codec` | The tile codec, in Blood |
| [`libs/embedded`](libs/embedded) | HEVC framing, audio, input and packet repair for embedded servers |
| `libs/common` | Wire format and encryption, used by both ends |
| `libs/server` | Everything a server does that does not depend on the system |
| `libs/client` | The same for clients |
| `libs/apple` | Swift code that the Apple apps share |
| [`apple`](apple) | The Xcode project and its scripts |
| `assets`, `third_party` | Fonts; other people's code, unchanged |
| `tests`, `tools` | Tests and measurements; packages and development VMs |
| `docs` | The protocol, and the state of each part |

## Build

For [NanoKVM](servers/nanokvm), use `./build.sh nanokvm` on x86-64 Linux with Docker and the tools listed in its guide. It builds its own RISC-V compiler and runs the package tests.

For the desktop and VM targets you need [Blood 0.0.30](https://github.com/anomalyco/blood/releases/tag/v0.0.30) and Clang 16 or newer. For ARM64 Linux and Apple targets, use Clang 18+ or Apple Clang 17+. Set `BLOOD_CC` to select a specific Clang executable. On Linux, install the OpenSSL development files and, for the command-line client, SDL 2 development files.

```sh
./build.sh codec      # first
./build.sh qemu       # or linux, cli, drive, ios
./build.sh web        # Go 1.25+, clang and wasm-ld
```

`./build.sh help` lists the parts. The Linux desktop needs Wayland, `wayland-scanner`, xkbcommon, PipeWire and systemd development files. libei is optional. `tools/linux.sh` uses Docker to make both Debian packages, the portable archive and the matching setup script after building `codec` and `web`.

See [Windows](servers/windows) and [Apple](apple) for the native builds. Native x86-64 builds of the codec require AVX2. The browser viewer uses WebAssembly. For checks, signing and publication see [Making a release](docs/RELEASING.md).

## How it works

SPICE is slow because QEMU hands it new pixels on a 30 ms timer, so it cannot pass 33 frames/s. Vein does not use that path.

1. `veind` is the guest's GPU. Stock QEMU gives the virtual GPU to it over `vhost-user`, so no QEMU or libvirt patch is needed.
2. It maps the guest framebuffer and reads it in place. There is no capture copy.
3. The Blood core finds the 16x16 tiles that changed and packs each one so that it fits in one UDP packet.
4. A lost packet costs only its own tiles. The server resends their current pixels, not the old packet.
5. The client draws a frame when it arrives, with no vsync wait. It draws the pointer itself, so pointer motion has no network delay.

### Text and video

Tiles are exact, so text stays sharp, but a moving picture in exact tiles can fill a Wi-Fi link. For clients that can decode it, `veind` sends the parts of the screen that keep moving as HEVC video, compressed by a graphics chip through VA-API. It chooses per tile, from what is on screen:

- Photos and film that keep changing become video. Text and still parts stay exact tiles, also beside a playing film.
- A tile that stops moving is sent again, exact.
- Moving text stays exact while the link can carry it at 40 frames/s or more. Below that it becomes video until it stops.
- The resolution never changes. The video bit rate follows the link.

Without a chip that can encode HEVC, or with `--video off`, everything stays in tiles. Shared desktop and VM sessions also use tiles, so viewers with different decoders can watch together.

### NanoKVM

The [NanoKVM server](servers/nanokvm) uses the board's hardware encoder for the whole HDMI picture. It targets up to 1080p at 30 fps. The iPhone sends keyboard and pointer events to the board, which presents them as USB devices to the computer. Optional stereo audio travels over that same cable. This server has no clipboard or exact tiles.

### Encryption

Traffic is encrypted (X25519 and a pre-shared key, then AES-256-GCM). The implementations use OpenSSL on Linux, system libraries on Windows and Apple devices, and Go's standard library in the browser helper and on NanoKVM. A one-time invitation authorises the new device's own key. The server enforces its permissions.

## Measured against SPICE

Same VM, guest program and machine, 1920x1080, both on loopback. SPICE used its LAN settings (compression and streaming off). The guest draws at most 300 frames/s. Only complete frames count.

| Test | SPICE | Vein |
|---|---|---|
| Small updates | 33 fps | 300 fps (test limit) |
| Full-screen text motion | 31 fps | 300 fps (test limit) |
| Full-screen photo motion | 31 fps | 286 to 298 fps |
| Key to pixel, still screen | 16 ms | 0.9 ms |
| Key to pixel, small updates | 20 ms | 5.5 ms |
| Key to pixel, text motion | 22 ms | 6.4 ms |
| Key to pixel, photo motion | 25 ms | 7.8 to 16.6 ms |

Ryzen 9 9950X with other VMs running, 4 encoder threads, two runs each. A real network and screen set lower limits.

## Limits

- The panel sets what you see: a 120 Hz screen shows 120 frames/s. More frames still cut delay.
- Lossless 1080p text motion is about 5 Mb per frame, and noisy photo motion about 14 Mb. On 1 Gb/s that is roughly 190 and 65 frames/s.
- Without video, when a full link holds motion below 60 frames/s, tiles that keep changing go lossy if that is faster. They return to exact pixels when motion stops.
- No 3D acceleration, passed-through GPU, microphone, USB redirection, second screen or live resize yet.
- Up to 32 devices and pending invitations per display, one active controller and up to three viewers. Viewers can see the screen and hear supported audio. They cannot type, move the pointer or share the clipboard.
- Every connection sees the same desktop. Pairing a person gives their device access to that screen, including any sensitive information on it. Use the host OS to manage logins.
- The original shared key remains compatible until revoked. Anyone with a copy has the same access. Re-pair each device before disabling the shared key.
- Blood is pre-alpha. The build is tied to 0.0.30.

## Tests

`(cd libs/codec && blood test)` runs the codec tests. `tests/bench_vein.sh rect 1920x1080` and `tests/bench_spice.sh rect 1920x1080` run the comparison after `tests/mkinitrd.sh`. `LINK="2 200 1000"` before the first adds 2% loss, 200 us delay and a 1 Gb/s limit.

On Linux, build `codec`, `qemu`, `cli`, `linux` and `access`. Run `tests/apple-session.sh` to include the portable Swift client, then `python3 -m unittest discover -s tests -v`. The [browser integration tests](clients/web) run real UDP sessions in Chromium, Firefox and WebKit. After building `web` and running `tools/linux.sh`, run `tests/packages.sh` for installation and permissions, `tests/upgrade.sh` for connections to and from 0.1.1 and `tests/discovery.sh` for IPv4, IPv6 and dual-stack discovery. All three package tests run in isolated containers.

On Linux, `tests/bench/blooddesk.sh > comparison.csv` compares Vein's lossless tiles with [BloodDesk 3.4.1](https://github.com/Dafenxz0/blooddesk/tree/v3.4.1) in Zstd, raw and DEFLATE modes. It downloads and checks the pinned sources, builds both codecs with Blood `--opt 3`, and checks every decoded frame. Set `CPU` to pin the test to one logical CPU. The CSV gives encode and decode times and payload bytes for identical 1080p and 1440p frames, excluding painting, capture, network transport and display.

The wire format is in [docs/PROTOCOL.md](docs/PROTOCOL.md).

## Contributing and licence

See [CONTRIBUTING.md](CONTRIBUTING.md) and [SECURITY.md](SECURITY.md). MIT, Copyright (c) 2026 Upcastr. The NanoKVM patch and combined NanoKVM application are under GPL version 3. See [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).
