# Vein Server for the Mac

Shares the Mac it runs on, from the menu bar. macOS 15 or newer, Apple silicon. `*.m` captures the screen and sound and takes input back; `app/` is the window.

Use the [release disk image](https://github.com/blooddownunder/vein/releases) when available. Drag **Vein Server** into Applications to share this Mac. Install **Vein** as well if you want to [connect to other computers](../../clients/macos). To make a local disk image from the Apple source ZIP or a checkout, follow the [Apple build instructions](../../apple/README.md) and run `bash apple/quickstart.sh mac`.

1. Open Vein Server. Allow Screen Recording for the picture and sound, and Accessibility for keyboard and mouse. Turn on **Share this Mac**.
2. With no viewers connected, choose **Pair a device**. Name it, choose **View only** or **Remote control** and confirm the LAN address. If there are several IPv4 or IPv6 addresses, choose one on the same network as the other device.
3. Choose **Create invitation**. Scan the code on an iPhone or choose **Copy invitation** for a laptop. Connect within five minutes. Use a new code for each device.
4. Choose **Manage** to remove a pending invitation or revoke access for one device. Disabling the original shared key disconnects every client still using it.

Vein excludes its own server windows from capture. **Copy invitation** marks the link as sensitive, transient and local to this Mac. Send it privately to the intended device. If you change your mind, revoke the pending invitation under **Manage**.

**Discoverable on this LAN** advertises the computer name, version and port through Bonjour. Clients still need a private invitation. Use only on trusted networks. Turn off sharing in the menu bar to disconnect everyone. Stopping capture in macOS or denying Screen Recording also turns sharing off. After restoring permission, turn **Share this Mac** back on explicitly.
