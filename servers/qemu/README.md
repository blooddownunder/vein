# Vein for VM hosts: Proxmox VE and libvirt

`veind` is the virtual machine's graphics card, keyboard, tablet and sound card. Nothing is needed inside the guest except for the clipboard.

| Folder | What |
|---|---|
| `*.c` | `veind`. Build it with `./build.sh codec` and `./build.sh qemu` in the main folder |
| `package/` | The `vein` command, systemd units and package scripts. `tools/deb.sh` makes the `.deb` |
| `guest/` | The clipboard agent for Linux guests |

## Set up a display

Use a trusted network. You need x86-64 with AVX2, QEMU 8.2 or newer, and Debian 12+, Ubuntu 24.04+ or Proxmox VE 8+. Check the guest requirements and limitations below before changing a production display. Keep a way to reach the host independently.

On the host, download `vein-setup.sh` from the [0.2.0 release files](https://github.com/blooddownunder/vein/releases) and verify its SHA-256 against `SHA256SUMS.txt`. Replace **104** with the Proxmox VM ID or the libvirt VM name. Run as root or a user with sudo:

```sh
bash vein-setup.sh vm 104 --device Phone
```

The script verifies and installs `vein_0.2.0_amd64.deb` and runs `vein setup`. You can put the `.deb` beside the script for offline use. With the package already installed, run `sudo vein setup 104 --device Phone`. Use `--no-pair` to configure a display without creating an invitation.

**Shut down the VM and start it again.** A reboot from inside the VM cannot attach new hardware. The code works once for five minutes. Scan it on your iPhone and confirm the address. To get a fresh code, run `sudo vein pair 104 --device Phone`.

Pairing uses the live display’s address and port. With the VM off, it uses the settings for the next start. When the display listens on all interfaces, Vein checks the host’s default route. On a LAN without a gateway it uses `ip` from `iproute2` to find an active LAN address, falling back to the host name. Check that the phone can reach the suggested **host** address, especially with several bridges or a VPN.

Use `sudo vein pair 104 --device Phone --address 192.168.1.20` to choose the address in the invitation. A reachable host name also works. To change the listener itself, run `sudo vein attach 104 --listen IP` and fully shut down and start the VM.

## Give a laptop its own access

```sh
sudo vein pair 104 --device 'Jo laptop' --link
sudo vein pair 104 --device 'Sam phone' --view-only
sudo vein devices 104
sudo vein revoke 104 DEVICE_ID
```

Paste the private link into [Vein Remote](../../clients/web) or [Vein for Mac](../../clients/macos). Each invitation is separate. Omitting `--view-only` permits control. If another device is controlling the display, choose **View only** or deliberately **Take over**. Revoke individual invitations or devices using the ID printed by `devices`.

`sudo vein key 104` and `--qr` on that command expose the original shared key. Use `pair` for new devices. After migrating all older clients, `sudo vein revoke 104 legacy` disables their shared key together.

## Operations and upgrades

- `sudo vein list` shows the VMs and current state. `sudo vein doctor 104` checks the socket, active version, mode and port. Use `--json` for scripts. Allow UDP on the indicated port (4900 and up) from your trusted devices only.
- `sudo vein attach 104 --discoverable` enables LAN discovery at the next full start. Use `--no-discovery` to turn it off. Install `avahi-utils` and enable Avahi on the host. The unprivileged `vein-discovery@104` service advertises the display name, version, port and any specific listening address while the VM display runs. It has no access to pairing keys. If publication fails, `vein doctor 104` reports it and direct invitations still work.
- `sudo vein attach 104 --help` lists port, mode and sound. Settings live in `/etc/vein/104.conf`. `sudo vein detach 104` removes the VM’s pairings and stops advertising it. On a running 0.2.0 display this also disconnects viewers and ends control. Power off and start again to switch back to the previous display. A running 0.1.1 display keeps its shared key until shutdown.
- `sudo vein update` checks for a newer public version. Upgrade with the new host `.deb`. On a running VM the old display keeps working until the next full shutdown and start. An active 0.1.1 display must complete that cycle before you can use managed pairing. **Never restart the display service on a live VM.**

## Host and guest requirements

- `vein attach` keeps what is in the VM's `args:` line or XML, and removing the package gives every VM its old display back.
- On libvirt, Vein replaces the SPICE or VNC console. `vein detach` restores the console, its audio devices and SPICE channels. The QEMU guest agent stays connected through its own channel.
- On Proxmox a clone, a restored backup or a VM from another node gets its own key and port. Keys belong to the node, so after moving a VM, pair again.
- Live migration and snapshots with memory do not work while a VM has a Vein display: QEMU refuses them. Backups and disk snapshots do.
- NUMA is refused, and memory hotplug with it.
- Updating the package restarts only the servers of VMs that are off. A running VM takes the new version when it is powered off and on.
- If the server stops, the VM runs on without a screen until it is powered off and on.
- Boot screens need UEFI. With SeaBIOS the picture starts when the guest's driver does.
- Windows guests need the virtio display and input drivers. Sound goes through an emulated Intel card. There is no clipboard for them this way, and the pointer moves with the picture. The [Vein app inside Windows](../windows) has both.

Video needs a render node with HEVC encoding under VA-API (libva and the chip's driver, such as `mesa-va-drivers`). `veind` uses the first that works; `--video-node` picks one and `--video-rate` caps the bit rate, both in `OPTIONS` of the settings file. The log says `video on ...` when a client uses it.

## Sound and clipboard

`veind` is also the guest's sound card (virtio-snd over `vhost-user`), so sound needs no software in the guest. It is sent uncompressed, about 3 Mb/s while something plays and nothing in silence. The client waits 40 to 200 ms before playing, as the network needs.

The clipboard needs an agent in the guest: copy `guest/` there and run `sudo guest/install.sh`. It works with Wayland desktops that have data-control, such as Hyprland, Sway and KDE, and carries text and PNG images up to 32 MB, both ways. There is no microphone yet.
