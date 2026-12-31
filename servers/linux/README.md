# Vein for Linux desktops

On Linux, **Vein Remote** opens the [browser viewer](../../clients/web). **Vein Sharing** manages a Wayland desktop as the signed-in user. Sharing needs x86-64 with AVX2, systemd, Wayland and PipeWire. Keep the computer on a trusted network.

## Install

Get `vein-setup.sh` from the [0.2.0 release files](https://github.com/blooddownunder/vein/releases) and check its SHA-256 against `SHA256SUMS.txt`. In a terminal in your desktop session, choose **one** command. Run without sudo. The desktop installer asks for elevation only to install its Debian package.

```sh
bash vein-setup.sh viewer       # user install, no sharing
bash vein-setup.sh desktop      # Debian 12+ or Ubuntu 24.04+: viewer and sharing
bash vein-setup.sh portable     # user install with sharing, no root
```

The setup script checks the package checksum. To install offline, put `vein-remote_0.2.0_amd64.deb` (desktop) or `vein-0.2.0-linux-x86_64.tar.gz` (viewer or portable) beside it. The user install needs Python 3.9+ and uses `~/.local/lib/vein` and `~/.local/bin`; add the latter to your PATH if needed. The viewer option installs only the viewer and its management files, leaving any existing sharing service alone. To run without Python, open `./vein-viewer` inside the extracted `vein-0.2.0-linux-x86_64/` folder.

You can also install the desktop `.deb` directly, then open **Vein Sharing** or run `vein-setup install`. The package alone leaves sharing off. Use `--output NAME` to select an output, `--port 4901` to change the port or `--discoverable` to advertise the display through Avahi. The default is UDP 4900 on every address. Use `--listen IP` to bind one address.

## Allow screen sharing

- **Hyprland and Sway:** Vein uses Wayland capture directly, with a screencopy fallback for older wlroots compositors.
- **GNOME and KDE Plasma:** select a screen and allow sharing in the system dialog. Leave "remember" ticked to reuse that permission. Until you approve, Vein pauses connections, invitations and LAN discovery. On GNOME, enable **Allow Remote Interaction** for keyboard and pointer control. Both packages include libei for precise input on scaled displays. On older GNOME portals without this support, use 100% scaling if the pointer cannot reach the edge.
- **Stop or denial:** the desktop's Stop button or a refused request ends current sessions. Run `vein-setup start` to ask again. To turn off sharing across logins, use `vein-setup stop`.
- **Locked screens:** KDE can be unlocked from a client. GNOME ends every remote session when it locks and allows none until someone unlocks it at the desk. Vein keeps the screen from locking by itself while you are connected, and comes back after an unlock. For use without anyone there, turn off GNOME's automatic lock.

## Pair and manage devices

Disconnect viewers before showing an invitation. Scan the displayed code on the iPhone. It works once for five minutes. Issue a separate invitation for a laptop and paste its private link into the viewer. Close the terminal containing any unused code before others reconnect: Wayland capture can include the terminal. If the portal took longer to approve or the code expired, choose **Invite a phone or laptop** in Vein Sharing or use `pair` again.

```sh
vein-setup pair --device Phone
vein-setup pair --device 'Jo laptop' --link
vein-setup pair --device Guest --view-only
vein-setup devices
vein-setup revoke DEVICE_ID
```

Invitations use the running server’s port and listening address. When it listens on all addresses, Vein checks the default route. On an isolated LAN without a gateway, it uses `ip` from `iproute2` to find an active LAN address, falling back to the computer name. No internet connection is needed. Check the address if you have several adapters or a VPN. For example, `vein-setup pair --device Phone --address 192.168.1.20` puts that address in the invitation without changing the listener.

Use `vein-setup revoke legacy` to disable the original shared key after moving older clients to separate invitations.

## Diagnose, update or remove

- `vein-setup doctor` checks the running version, capture permissions, address, UDP port and discovery status. Use `--json` for scripts. Install `avahi-utils` and start Avahi for `vein-setup nearby` and optional discovery. If discovery fails, a direct invitation still works.
- `vein-setup stop` disables sharing and automatic startup. `vein-setup start` enables and restarts the last configuration.
- `vein-setup update` checks the latest public release. Installing a new `.deb` alone leaves the running service alone until `vein-setup start`. Running the desktop or portable setup script restarts sharing and disconnects clients. It keeps the port, listening address, screen and discovery setting unless you change them.
- `vein-setup install --no-discovery --no-pair` stops advertising without changing the other settings. `--reset-options` starts over with the defaults, including listening on every address unless you also pass `--listen IP`. If you used a custom `--key-file`, review the settings before switching to managed pairing: devices using that file will need new invitations.
- `vein-setup uninstall` removes the user service and user-installed programs, keeping pairings. For a system package, then run `sudo apt remove vein-remote`.

If you install the per-user viewer alongside the desktop `.deb`, **Vein Sharing** and commands such as `vein-setup pair` still manage the system package. `~/.local/bin/vein-setup uninstall` removes just the per-user viewer in this case. Use `/usr/bin/vein-setup uninstall` to disable the packaged service.

For development, install `libei-dev` before building for GNOME or KDE. `./build.sh codec`, `./build.sh linux` and `./build.sh web` make the server, setup tool and viewer in `build/`.
