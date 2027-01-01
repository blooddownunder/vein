# State of each part

The 0.2.0 checks below are separate from the earlier platform tests and benchmarks from 25–27 December 2026.

## 0.2.0 candidate

With Blood 0.0.30, all six codec tests and four embedded tests passed in both debug and release builds on Linux. The lossless benchmark decoded all 6,144 measured frames exactly. Each frame had the same payload size as with Blood 0.0.29.

The NanoKVM compiler patch passed 30 targeted compiler tests and produced matching host and RISC-V headers. Both the original and SDK-compatible archives produced the same bytes as the host under QEMU with the generic RV64GC and T-Head C906 CPU models, using both glibc and musl.

The Linux regression suite covers the portable Swift client, the private desktop portal, VM setup, the iOS simulator harness and offline release checks. The platform results below span the 0.2.0 candidate builds, including disposable VMs, isolated networks and GitHub-hosted runners. On Ubuntu 26.04 we also ran the Go 1.25.14 race tests, built the Linux and Windows viewers, exercised the three browser engines and checked HEVC recovery in WebKit.

| Area | Checked | Still to check |
|---|---|---|
| Shared displays | Local clients and synthetic desktop: independent pairing, three viewers, exact pixels, loss repair, permissions, clipboard, late audio joins, handover and revocation. Held input releases under delayed acknowledgements | Mixed physical devices on Wi-Fi |
| Phone and laptop together | Paired the Swift session code on Linux with each of Chromium, Firefox and WebKit on the same UDP display. Watched together, transferred control and restarted the server. Reconnection respected the current controller. Revoking the phone left the laptop able to reconnect with its saved key | An iPhone and laptop on the same LAN |
| Browser viewer | Go race tests. Source and packaged viewers in Chromium 161, Firefox 162 and WebKit 27.2 on Linux: interrupted pairing and WebAssembly download, tab reload, control, viewing, pointer and buttons, resizing, handover, revocation, saved reconnect, address changes and server restart. Separate Linux and Windows launches sharing a saved pairing | System browsers on physical devices |
| Discovery | The packaged viewer found all 15 packaged VM advertisements twice on each isolated IPv4, IPv6 and dual-stack LAN. Also checked split DNS-SD replies, address hints, networks without a default route and opt-in Windows advertising | Bonjour on Apple devices, mixed physical networks |
| Browser HDMI | WebKit with GStreamer decoded real HEVC key and predicted pictures from synthetic HDMI input through the packaged NanoKVM server source and Linux viewer. Recovered after lost video and a dropped repair request, shared a live capture, delivered keyboard input and reconnected a viewer. The tested Chromium and Firefox builds lacked HEVC support. All three engines checked decoder failures and refusal before pairing when HEVC is unavailable | HDMI from a physical NanoKVM, other OS and browser decoder combinations |
| Linux setup | Debian and per-user installs, upgrade, preservation and explicit reset of sharing options, and removal. Debian 13 VM with Sway: systemd settings preserved on reinstall, 1280×720 capture, IPv6 to IPv4 fallback, interrupted pairing, saved reconnect and refusal to print credentials while connected | Physical desktops and more Wayland compositors |
| From download to reconnect | Installed the LAN preview packages in fresh Debian 13 guests with Sway 1.10.1. Chromium and Firefox each passed on IPv4, IPv6 and dual-stack networks. Checked the launchers, diagnostics, opt-in discovery, QR pairing, three independent devices, exact pixels, keyboard and pointer input, view-only restrictions, resizing, takeover, individual revocation, saved reconnect, service restart, recovery after a network drop and removal | Independent machines on a physical LAN |
| Linux upgrades | On a private Sway 1.11 desktop, the 0.2.0 SDL client and browser helper connected to the published 0.1.1 server. The 0.1.1 client and a 0.2.0 viewer shared the upgraded server while the display changed from 800×600 to 640×480. Both captured every pixel correctly. Verified saved reconnect, typing, clicks and revocation of the original key across a restart | Other compositor versions and physical displays |
| GNOME and KDE | Installed the desktop package in separate Debian 13 VMs with GNOME Shell 48.7 and KWin 6.3.6, virtual displays and PipeWire 1.4.2. Verified Cancel, retry and blocked pairing before consent. Restarting the service reused the saved permission and device key. The controller and viewer stayed connected through two resolution changes. Pointer input was accurate at 125% scaling. GNOME’s sharing indicator and KDE’s **End** action each disconnected both clients and cleared the permission token | Physical GPUs and several monitors with this build |
| VM hosts | Disposable Debian 13 (libvirt) and Proxmox VE 9.3.1 guests: live upgrade from 0.1.1, offline setup, address changes and live detach without stopping QEMU. On libvirt, detach ended both managed and shared-key sessions, stopped discovery and allowed a fresh attachment. Unrelated QEMU arguments survived sound-card changes and purge. On nested Proxmox, verified VM pixels, independent pairing, busy, viewing, takeover, revocation, saved reconnect, IPv6 and restoration of the previous console settings | New pairing flow on a physical Proxmox installation |
| Windows | Native x64 build and unsigned MSI in a Windows 11 VM. Three WebSocket connections to the installed viewer and service: desktop pixels, busy, viewing, takeover, revocation and saved reconnect. IPv4/IPv6 address selection, DNS-SD enabled and disabled, 0.1.1 upgrade, shortcuts, diagnostics, reinstall, repair and removal. Verified the viewer and notices in the standalone ZIP match the installed files byte for byte | Distribution signing and physical machines |
| Apple project | [Hosted Xcode 26.6](https://github.com/blooddownunder/vein/actions/runs/52916403261) built both Mac apps and the iPhone app from the Apple source ZIP. Checked the iPhone privacy manifest, empty connection presets, fonts, keyboard maps and Metal shaders. Mounted the ad hoc Mac DMG and verified its contents, architectures and signatures | Distribution signing, notarisation, IPA export and TestFlight |
| Apple sessions | The hosted iOS simulator passed invitation entry, saved reconnect and explicit handover. On Linux, Swift 6.2.3 tests covered terminal QR codes, pasted invitations, migration, replacement, rapid reopen, watch, request control, takeover, paste cancellation, saved edits and restart recovery. Simulated failed frame uploads and verified retry and input gating | Camera scanning, Keychain, Metal and VideoToolbox on physical devices |
| Apple interoperability | Thirteen Linux checks passed with the app’s Swift and C networking code linked to Apple’s Swift Crypto 3.12.3. Tested Swift Crypto and OpenSSL clients and servers together, then Swift Crypto on both sides. Covered pairing, simultaneous viewers, picture repair, handover, saved reconnect, lost disconnect messages with all viewer slots occupied and revocation | A physical Mac and iPhone sharing a display |
| NanoKVM | Shared capture, account roles, Go race tests and browser build. RISC-V emulation, HEVC and audio interop, installation, upgrade, startup recovery and stock rollback | The multi-device build on an SG2002 board |
| Downloads | Tested the published 0.1.1 snapshot, a private 0.2.0 candidate and a simulated 0.2.0 release in Chromium, Firefox and WebKit. Checked desktop and mobile layouts, keyboard navigation, copying commands and links without JavaScript. A download stayed open across a preview refresh. An altered setup script failed verification and left the previous preview and public build intact | Signed GitHub draft, public release and site deployment |
| Private LAN preview | Fetched all 13 package and metadata files and 18 guides over HTTP. Compared the separate Apple ZIP with its checksum and all 113 source files. Chromium copied the four LAN commands. In a disposable container, each command downloaded and verified both files. The viewer installed and uninstalled under an unprivileged account. VM and NanoKVM setup stopped at empty target prompts, and desktop setup refused to run without Wayland | A signed public release over HTTPS |
| Copied commands | PowerShell 7.7.1 on Linux verified both versions of the MSI and the 0.2.0 viewer ZIP and rejected damaged or missing files. Bash, zsh and dash each verified the Apple ZIP, installed the Linux viewer offline, checked its version and removed it. Tested all four public setup commands with simulated downloads, including cancelled VM and board prompts | Published 0.2.0 downloads, Windows PowerShell and macOS Terminal |

We ran the six Debian browser and network combinations three times, including two runs with `tests/desktop/run.sh`. Discovery took about 1.8–1.9 seconds. The first picture arrived 67–95 ms after confirming a decoded QR invitation and 51–108 ms after selecting a saved computer in a newly launched viewer. The two users ran in separate network namespaces on the same VM with no external network. These times exclude scanning the code and launching the browser. Physical network and device performance will vary.

During a network drop the display may still hear the client after the client has stopped hearing the display. An early reconnect could then report **In use** because the previous session still occupied the controller slot. The browser and Swift clients now allow that session to expire during automatic recovery. We tested an interrupted idle connection in all three browsers and dropped every disconnect packet during a quick background and foreground cycle in the Swift client. A different device that acquired control during an outage kept it.

With all three viewer slots occupied, an interrupted viewer reconnected automatically while the other two continued watching. We checked this in Chromium, Firefox, WebKit and the portable Swift client. A fourth viewer connecting manually got an immediate limit message and kept its pairing for later.

The packaged portal test runs on Debian 13. It caught a failure where the first viewer received a picture, but the next viewer connected to a blank screen. The test now checks that the replacement PipeWire stream carries traffic. It also checks that the `ConnectToEIS` input connection survives a viewer reconnect and closes on Stop. Other cases cover the older D-Bus fallback, permission refusal, locking, unlocking and missing streams.

On headless Sway 1.11, starting a second capture with the 0.1.1 server could close the desktop when Vein replaced the only pointer. The 0.2.0 server keeps that pointer across connections and creates a replacement before releasing the old one when the display changes. `tests/upgrade.sh` uses a fresh 0.1.1 process for each client and checks repeated connections to the same 0.2.0 server.

On GNOME and KDE, we changed the shared display from 1280×800 to 1024×768, typed into a full-screen app and clicked at (930, 660). The app received the exact text and coordinates. After returning to 1280×800, both clients’ captured pictures matched the original byte for byte. KDE briefly included the pointer in the picture until it moved.

At 125% scaling, the viewer showed 1600×1200 pixels and the desktop app used 1280×960 logical coordinates. All five pointer checks passed on both desktops, including (0, 0) → (0, 0), (1500, 1125) → (1200, 900) and the bottom-right pixel (1599, 1199) → (1279, 959).

Only [published releases](https://github.com/blooddownunder/vein/releases) are public downloads. Release automation requires separate credentials and approval.

The following platform results and measurements are from the earlier builds.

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
- A frozen protocol. Version 1 can still change, so use a server and a client of the same version.
- An apt repository and public App Store distribution. Windows and Apple distribution packages need the publisher's signing identities.
- A server that survives its own restart. When `veind` stops, the VM has no screen until it is powered off and on, because QEMU does not reconnect.
- Browser audio and shared clipboard. The browser viewer currently uses a local UDP helper.

## Measured

Ryzen 9 9950X with other VMs running (load 9 to 18), 25 December 2026. Same guest program, 1920x1080, server and client on the same machine. SPICE with compression and streaming off, its LAN setting. The guest draws at most 300 frames/s. Two runs each; one SPICE run that returned no frames was repeated.

| | SPICE | Vein |
|---|---|---|
| Small updates | 33 fps, key to pixel 19.6 ms | 300 fps, 5.4 to 5.5 ms |
| Full-screen text motion | 31 to 32 fps, 21 to 22 ms | 299 to 300 fps, 6.3 to 6.4 ms |
| Full-screen photo motion | 31 fps, 24 to 26 ms | 286 to 298 fps, 7.8 to 16.6 ms |
| Key to pixel, still screen | 16 to 17 ms | 0.9 ms |

Vein used 4 threads. Text at 300 fps is 1.6 Gb/s and photo motion 4.3 Gb/s, so a real network or a real screen sets the limit first.
