# Vein for VM hosts: Proxmox VE and libvirt

`veind` is the virtual machine's graphics card, keyboard, tablet and sound card. Nothing is needed inside the guest except for the clipboard.

| Folder | What |
|---|---|
| `*.c` | `veind`. Build it with `./build.sh codec` and `./build.sh qemu` in the main folder |
| `package/` | The `vein` command, systemd units and package scripts. `tools/deb.sh` makes the `.deb` |
| `guest/` | The clipboard agent for Linux guests |

## Install and use

```sh
sudo apt install ./vein_0.1.0_amd64.deb      # made by tools/deb.sh
sudo vein attach 104                         # libvirt: the VM's name
sudo vein key 104 --qr                       # a code for the iPhone camera; without --qr, the key as text
```

Then shut the VM down and start it again. `vein list` shows the VMs and who is connected, `vein detach 104` gives the old display back, and `vein attach 104 --help` lists port, mode and sound. The settings are in `/etc/vein/104.conf`.

- `vein attach` keeps what is in the VM's `args:` line or XML, and removing the package gives every VM its old display back.
- On libvirt, Vein replaces the SPICE or VNC console. `vein detach` restores the console, its audio devices and SPICE channels. The QEMU guest agent stays connected through its own channel.
- On Proxmox a clone, a restored backup or a VM from another node gets its own key and port. Keys belong to the node, so after moving a VM, pair again.
- Live migration and snapshots with memory do not work while a VM has a Vein display: QEMU refuses them. Backups and disk snapshots do.
- NUMA is refused, and memory hotplug with it.
- Updating the package restarts only the servers of VMs that are off. A running VM takes the new version when it is powered off and on.
- If the server stops, the VM runs on without a screen until it is powered off and on.
- Boot screens need UEFI. With SeaBIOS the picture starts when the guest's driver does.
- Windows guests need the virtio display and input drivers. Sound goes through an emulated Intel card. There is no clipboard for them this way, and the pointer moves with the picture. The [Vein app inside Windows](../windows) has both.

Needs x86-64 with AVX2, QEMU 8.2 or newer, and Debian 12+, Ubuntu 24.04+ or Proxmox VE 8+. Open the VM's UDP port, 4900 and up, to your clients only.

Video needs a render node with HEVC encoding under VA-API (libva and the chip's driver, such as `mesa-va-drivers`). `veind` uses the first that works; `--video-node` picks one and `--video-rate` caps the bit rate, both in `OPTIONS` of the settings file. The log says `video on ...` when a client uses it.

## Sound and clipboard

`veind` is also the guest's sound card (virtio-snd over `vhost-user`), so sound needs no software in the guest. It is sent uncompressed, about 3 Mb/s while something plays and nothing in silence. The client waits 40 to 200 ms before playing, as the network needs.

The clipboard needs an agent in the guest: copy `guest/` there and run `sudo guest/install.sh`. It works with Wayland desktops that have data-control, such as Hyprland, Sway and KDE, and carries text and PNG images up to 32 MB, both ways. There is no microphone yet.
