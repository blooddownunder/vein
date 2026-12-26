# State of each part

What has been tried, what has not, and what is missing. "Tested" means tried by us on 25–27 December 2026.

## VM hosts

`vein attach` writes the VM's `args:` line (libvirt: its XML), and systemd starts a server when the VM's QEMU opens the socket, so no hookscript is needed. `vein-sync` follows memory changes, clones, restores and deletions.

| | Passed | Not tested |
|---|---|---|
| Proxmox VE 9.3.1, as a VM of its own | Install, attach, boot screens, Linux and Windows 11 guests with typing and sound, memory change, clone, restore, live backup, disk snapshot, delete, host reboot with autostart, detach, reinstall while VMs run, removal, a phone code read back by a decoder | A cluster and HA, the Proxmox firewall switched on, a real graphics chip, PVE 8 |
| libvirt on Ubuntu 24.04 (QEMU 8.2) | Attach, boot, typing, libvirtd restart, detach, removal | Debian 12 as a host, Fedora and other SELinux systems |

Vein is the VM's graphics card (`vhost-user`) and reads the guest's memory in place. That is why it is fast, and why QEMU refuses live migration and snapshots with memory. A slower mode that listens to QEMU's own card (`-display dbus`) would allow both. It does not exist yet.

- QEMU ends the VM if its input or sound server dies before the guest system has loaded (an assertion of its own). After that the VM only loses the screen.
- Proxmox holds its lock for up to 30 seconds when a VM starts within milliseconds of stopping. That happens without Vein too.

## Desktops

| | Tested | Not tested, or missing |
|---|---|---|
| Linux, `servers/linux/` | In VMs, on Omarchy (Hyprland 0.57.2), GNOME 51 and Plasma 6.8 (Fedora 45): exact pixels, typing, shortcuts, mouse, wheel, drag, text and PNG clipboard both ways, sound, reconnecting, `vein-server install`. On GNOME and KDE also: 125% scaling, changing the mode while connected, connecting after a reboot with nobody there | A real graphics chip and its video, Sway, COSMIC, older GNOME and KDE, several screens, turned screens, HDR |
| Windows, `servers/windows/` | On Windows 11 in a VM: sign-in screen, admin prompts, Ctrl+Alt+Del, lock and unlock, typing, text and PNG clipboard, sound, changing the resolution. The installer: first install, update while on, off and while a client watches, the same version again, an older one (refused), repair, silent, a failed install (leaves nothing), removal. The window at 100% and 150%, by keyboard, on a public network, with the port taken | **Hardware video: not written.** Code signing, real hardware, Windows 10, several screens, HDR, screen readers, other languages |
| Mac, `servers/macos/` | Sharing a Mac to a client; the video encoder with our decoder; building and signing | Older Macs and macOS versions, a notarised package |

The window of the Windows app runs without rights and only reads: the service writes who is connected to `HKLM\SOFTWARE\Vein\Status`. The switch and the code ask for an administrator, because only administrators may read the key.

What GNOME and KDE taught us:

- The portal works on several calls at once, so a key could go up before it went down. Input goes through `ConnectToEIS` (libei) instead. Without libei each call waits for the one before.
- GNOME's older input calls refuse part of a scaled screen. libei does not have this fault.
- GNOME ends the stream when the screen's mode changes. Vein opens a new one with the saved permission. KDE carries on.
- GNOME ends the session when it locks, and refuses new ones until somebody unlocks it at the desk. KDE does neither.
- When somebody presses Stop at the desk, sharing stays off until `vein-server` starts again.
- The name in the permission window needs a `.desktop` file whose program exists. KDE shows it; GNOME 51 still said "An app".

Hyprland, up to 0.57.2 and its main branch of 25 December 2026, gives an empty image when asked what the pointer looks like (its issue 15895). There Vein has the pointer painted into the picture, so it moves with the picture's delay instead of at once. In the test VM Hyprland paints it into the picture itself, so this still needs a try on a real graphics chip.

## Hardware KVM

We tested [NanoKVM](../servers/nanokvm) on one SG2002 RISC-V board running application 2.5.4. An iPhone connected with a QR code from the board's website. HDMI video, keyboard, mouse and 48 kHz USB stereo worked together. Upgrading kept the pairing and the stock backup. We also tested account permissions, key replacement, unpairing, encoder switching and recovery from failed installs in emulation.

The board sends full-screen HEVC. It targets up to 1080p at 30 fps; the VM measurements below apply only to QEMU. Other boards, application versions and clients are untested. Clipboard, exact tiles and separate cursor updates are absent. The browser's H.264 mode shares the encoder with Vein, so use MJPEG for a simultaneous web viewer.

## Missing

- An outside review of the handshake. It is our own design using standard cryptographic libraries.
- A key per device, which can be revoked, and a pairing code that expires. Today the code carries the one key.
- A frozen protocol. Version 1 can still change, so use a server and a client of the same version.
- Ready-made downloads: an apt repository, a signed Windows installer, a notarised Mac app, and the iPhone app in the App Store.
- A server that survives its own restart. When `veind` stops, the VM has no screen until it is powered off and on, because QEMU does not reconnect.
- A browser client. The codec already builds for WebAssembly; the connection would need WebTransport beside UDP.

## Measured

Ryzen 9 9950X with other VMs running (load 9 to 18), 25 December 2026. Same guest program, 1920x1080, server and client on the same machine. SPICE with compression and streaming off, its LAN setting. The guest draws at most 300 frames/s. Two runs each; one SPICE run that returned no frames was repeated.

| | SPICE | Vein |
|---|---|---|
| Small updates | 33 fps, key to pixel 19.6 ms | 300 fps, 5.4 to 5.5 ms |
| Full-screen text motion | 31 to 32 fps, 21 to 22 ms | 299 to 300 fps, 6.3 to 6.4 ms |
| Full-screen photo motion | 31 fps, 24 to 26 ms | 286 to 298 fps, 7.8 to 16.6 ms |
| Key to pixel, still screen | 16 to 17 ms | 0.9 ms |

Vein used 4 threads. Text at 300 fps is 1.6 Gb/s and photo motion 4.3 Gb/s, so a real network or a real screen sets the limit first.
