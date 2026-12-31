# Vein Remote 0.2.0

Pair a phone and a laptop to the same screen. Give each device control or view-only access and revoke it separately. A single-use invitation lasts five minutes. Next time, select the saved computer. If another device is controlling the screen, watch alongside it or choose **Take over**.

**Preview for trusted networks.** Keep the UDP port off the public internet. The handshake has had no independent security review. Check the [tested configurations](https://github.com/blooddownunder/vein/blob/v0.2.0/docs/STATUS.md) before upgrading.

## Choose a download

| Platform | Start here |
|---|---|
| [Windows 10 or 11 x64](https://github.com/blooddownunder/vein/tree/v0.2.0/servers/windows) | `vein-0.2.0-x64.msi` starts the sharing service and adds the viewer. To connect only, extract `vein-0.2.0-windows-viewer-x64.zip` and open `VeinViewer.exe`. |
| [macOS 15+, Apple silicon](https://github.com/blooddownunder/vein/tree/v0.2.0/servers/macos) | Open `vein-0.2.0-macos-arm64.dmg`. Drag **Vein** into Applications to connect, **Vein Server** to share. |
| [iPhone, iOS 26+](https://github.com/blooddownunder/vein/tree/v0.2.0/clients/ios) | Check the [download page](https://blooddownunder.dev/vein/#downloads) for TestFlight availability. Distribution through Apple is separate. |
| [Linux x86-64](https://github.com/blooddownunder/vein/tree/v0.2.0/servers/linux) | Download `vein-setup.sh` and run `bash vein-setup.sh viewer` to connect, or `bash vein-setup.sh desktop` to also share a Wayland desktop. Debian package: `vein-remote_0.2.0_amd64.deb`. Portable archive: `vein-0.2.0-linux-x86_64.tar.gz`. |
| [Proxmox VE or libvirt](https://github.com/blooddownunder/vein/tree/v0.2.0/servers/qemu) | On the host, `bash vein-setup.sh vm 104` installs `vein_0.2.0_amd64.deb` and adds the display. Substitute the VM ID or name. Shut down the VM and start it again to change its hardware. |
| [NanoKVM](https://github.com/blooddownunder/vein/tree/v0.2.0/servers/nanokvm) | Experimental, SG2002 RISC-V with application **2.5.4 only**. Review the backup and rollback instructions before running `bash vein-nanokvm-setup.sh root@BOARD` over SSH. Matching GPL sources and both archive checksums are included. |

The desktop and VM servers require AVX2 on x86-64. The Windows and Linux viewer opens in your browser using a local UDP helper. NanoKVM needs HEVC decoding support. The browser viewer has no audio or shared clipboard.

## Verify first

Check each downloaded file, including the setup script, against `SHA256SUMS.txt`. On Linux, run `sha256sum -c --ignore-missing SHA256SUMS.txt` in the download folder. On macOS, compare `shasum -a 256 FILE`; on Windows, use `Get-FileHash FILE -Algorithm SHA256`. With a recent GitHub CLI you can also run `gh attestation verify FILE --repo blooddownunder/vein --signer-workflow blooddownunder/vein/.github/workflows/release.yml`.

## Upgrading from 0.1.1

Existing keys continue to work until revoked. For separate permissions, use a fresh invitation for each device, then disable the original shared key. A VM upgrade leaves the running display alone. Wait for a full VM shutdown and start before using new pairing features; restarting the display service on a live VM can remove its screen. NanoKVM preserves its original account-bound pairing and stock backup.
