# Vein Remote on NanoKVM

See a computer’s HDMI output on your iPhone or Mac and control it over USB. The browser viewer can also connect if the browser and OS support HEVC through WebCodecs. Vein runs on the NanoKVM, so the computer needs no software. The same USB data cable carries keyboard, mouse and optional stereo sound.

**Experimental.** Only use this build on an SG2002 RISC-V NanoKVM running **application 2.5.4**. Keep it on a trusted LAN. The iPhone app needs iOS 26. Each release must be checked on hardware before general use.

## Install over SSH

1. Confirm the NanoKVM application shows `2.5.4` and `uname -m` on the board prints `riscv64`. Make a backup, keep power stable and allow 120 MiB free on the board. Keep a separate SSH connection available over Ethernet.
2. Finish any update, eject virtual media, disable USB networking and close other viewers. Installation restarts the NanoKVM services and disconnects the web console.
3. Download `vein-nanokvm-setup.sh` from the [release](https://github.com/blooddownunder/vein/releases) to a Linux or Mac workstation. Verify the script against the release checksums. Run this from the download directory, substitute the board’s address and verify its SSH host key:

```sh
bash vein-nanokvm-setup.sh root@192.168.1.50
```

The script downloads the matching package if it is missing and checks its pinned hash before SSH. For offline use, place `vein-nanokvm-2.5.4-riscv64.tar.gz` beside the script. **Keep this package away from the firmware and offline update pages.**

The installer verifies the upload, saves the original server and two capture libraries in `/kvmapp/.vein-stock-2.5.4/`, and replaces only those three files. The server embeds the matching website. The original web files, bootloader, kernel and application version stay in place. If either service fails its startup check the installer tries to restore the previous files.

**Upgrading Vein:** download the new script and run the same command. The installer checks the backup and the current installation before upgrading. It preserves pairings and the USB audio setting. After an interrupted install, use [Roll back](#roll-back) before trying again.

## Build from source

Use an x86-64 Linux machine with Docker, Git, curl, Go 1.25 or later, Node.js 24, pnpm 11, a C compiler, Clang and LLVM 21, binutils, OpenSSL development headers, FFmpeg with libx265, static BusyBox and static QEMU user mode with the `thead-c906` CPU. We tested on Ubuntu 26.04 with QEMU 10.2.1. Allow room for the Sipeed builder image (about 12 GB) and the compiler build.

```sh
git clone https://github.com/blooddownunder/vein.git
cd vein
./build.sh nanokvm
```

This target builds its own Blood compiler. You can set `BLOOD_SEED_ARCHIVE` to the absolute path of the official Blood 0.0.27 Linux x86-64 tarball, or let the build download it. The build checks the SHA-256 either way. To select different executables set `QEMU_RISCV64` or `LLVM_OBJCOPY`.

The build checks the package in emulation and writes `vein-nanokvm-2.5.4-riscv64.tar.gz`, the matching `vein-nanokvm-2.5.4-source.tar.gz` and their `.sha256` files to `build/nanokvm/`. It never contacts a board.

To install this local build after the checks above:

```sh
./servers/nanokvm/install.sh root@192.168.1.50
```

## Pair a phone or laptop

1. Connect HDMI and a USB data cable between the computer and the NanoKVM. Put your iPhone on the same trusted LAN. Limit UDP 4900 to that LAN. Never forward it to the internet.
2. Reload the NanoKVM website. Sign in as an administrator, change the default password and enable **Settings → Network → HTTPS**. Anyone who sees the QR code or its URL can use the key. HTTP exposes it to anyone observing the traffic.
3. Open **Settings → Vein Remote**. Choose an enabled account. `console.view` allows viewing and sound, while `console.control` allows keyboard and mouse too. Logging out of the paired account can revoke its key. For independent access, create a dedicated user under **Settings → Account**.
4. Give the device a name, check the LAN address and optionally restrict it to **View only**. Close other H.264 viewers and choose **Pair a device**. This tab switches to MJPEG to free the hardware encoder. Reloading restores your saved preference.
5. Scan the code with the iPhone Camera, tap **Open in Vein Remote** on the phone, or reveal the private link and paste it into the laptop viewer. Check the address, connect and allow Local Network access. The code disappears when the website sees that the device has paired. You can also choose **Done**. Repeat with a new invitation for each device.

Each invitation works once and expires in five minutes. Leaving the tab hides it. Revoke the pending invitation to cancel it sooner. Keep links and QR codes out of recordings and screenshots. For optional LAN discovery, enable mDNS in Network settings and turn on **Discoverable on this LAN**. The announcement contains no pairing information.

The board keeps up to 32 devices and pending invitations in `/etc/kvm/vein.json` (mode `0600`). An existing 0.1.1 pairing appears as **Original device**. One controller and up to three viewers share the encoder. To switch controllers, choose **Take over** from a second control-capable device. If you are watching, choose **Request control** first. The board releases the previous controller’s keys and keeps HDMI capture running through the switch.

**Revoke** disconnects just that device; revoking the last one stops the listener and removes the discovery announcement. Remove the matching saved entry on the client separately. Changing an account’s permissions or password can invalidate all of its pairings.

## Hear the computer

1. Use normal USB mode. Eject and disable virtual storage and turn off USB networking before changing the audio setting.
2. As administrator, enable **Settings → Vein Remote → USB audio**. The keyboard and mouse briefly reconnect. Audio starts off on a new install. The choice is saved in `/etc/kvm/vein-audio` and reapplied on boot when the USB configuration allows it.
3. Select **NanoKVM**, **USB Audio** or **Speakers (NanoKVM)** as the sound output on the computer. This is separate from HDMI audio. Selecting it may silence local speakers.
4. Connect in Vein Remote and turn on **Sound** in the session menu. The existing pairing works.

Any paired viewer can hear audio routed to this output. **Sound** controls local playback. Disconnect or disable USB audio on the website to stop capture. The board reads only the UAC1 gadget using `/usr/bin/arecord`. Linux 5.10 can also advertise an input to the computer; Vein sends no microphone audio back.

## Picture and sound

- The SG2002 encodes the whole HDMI picture as HEVC, targeting up to 1920×1080 at 30 fps and 3 Mbit/s. There are no lossless tiles, clipboard or separate cursor. The command-line client needs tiles and cannot display this stream.
- A blank picture with capture result `-5` means the H.264 viewer is using the same encoder. Switch the browser to MJPEG or close that viewer. Check HDMI is enabled and try a 720p source.
- Audio is 48 kHz, 16-bit stereo, about 1.55 Mbit/s during playback. Vein sends 5 ms blocks between video fragments, repairs missing packets using acknowledgements and pauses after 200 ms of silence. If sound is missing, check the computer’s output device and the USB settings above.

## Roll back

Before a vendor update, disable **USB audio** and choose **Revoke all devices**. Then run this on the NanoKVM over SSH:

```sh
sh /kvmapp/.vein-stock-2.5.4/install.sh rollback
```

This verifies the saved originals, restores all three files and restarts the stock services. Use the same command if installation was interrupted and the backup exists. If USB audio was still attached, reboot the board to restore the original USB configuration. If the website was unavailable, remove `/etc/kvm/vein.json` to discard the pairing.

## Source and tests

The build applies the patches in `servers/nanokvm/patches/` to [NanoKVM 2.5.4](https://github.com/sipeed/NanoKVM/tree/d8553cf40b476c7d1b3398dbd2a9ccc21cc07cec) and [Blood 0.0.27](https://github.com/anomalyco/blood/tree/635fdfc3b31d20361847ba01d5da6d3fd8193937). The modified NanoKVM application and its patch are under GPL version 3. See [third-party notices](../../THIRD-PARTY-NOTICES.md). The SDK libraries already on the board stay there.

The [embedded Blood library](../../libs/embedded/README.md) handles HEVC framing, sound, feedback and input. The Go server uses the shared Vein wire definitions, standard-library cryptography and NanoKVM accounts. The C++ capture service owns the encoder.

The build checks the native and emulated C ABI, sends HEVC and stereo through the iPhone client core, decodes the result with FFmpeg and checks USB input. It exercises the packaged website, account permissions, pairing, the Avahi service file, encoder switching, startup recovery and rollback in isolated containers. The Go tests check that handover keeps video and subscribed audio running, including when no one else is watching. A simulated `StartRecvFrame` failure is part of the encoder test.
