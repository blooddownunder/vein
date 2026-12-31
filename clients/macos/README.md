# Vein for the Mac (client)

Requires macOS 15 or newer on Apple silicon. Open the [release disk image](https://github.com/blooddownunder/vein/releases) when available and drag **Vein** into Applications. **Vein Server** is the separate [sharing app](../../servers/macos). To make a local disk image from the Apple source ZIP or a checkout, follow the [Apple build instructions](../../apple) and run `bash apple/quickstart.sh mac`.

Create a private invitation on the sharing computer, copy its link and choose **Paste invitation** in Vein. Check the address and access level and choose **Add and connect** within five minutes. Use a new invitation for each device. The key stays in Keychain.

Click a saved computer to return. If interrupted during pairing, choose **Finish pairing**. When you replace a pairing, the original stays available until the new one authenticates. Control-click a computer to edit or delete it. Changing its address, port or key closes the session. You can rename it or change its keyboard layout while connected. Revoke access on the sharing computer to block the device.

If someone else controls the display, choose **View only** to watch alongside them or **Take over** to move control. A viewer can follow the remote pointer and hear supported audio. Input and clipboard sharing are disabled. If you have control permission, choose **Remote → Request Control** to switch back. Automatic reconnection never takes over.

**Nearby and help** lists advertised computers, explains connection checks and checks for updates. Expand a display to connect to a matching saved computer or paste a fresh invitation. Verify any address difference with the owner. For host names, Vein tries multiple IPv6 and IPv4 addresses if necessary.

For an original shared key, click **Add connection**, enter its host and UDP port, then use **Paste Key** for a copied 64-digit hex key or **Choose File…** for a key file. Click **Save**.

- Command is Super, Option is Alt, right Option is AltGr. On Omarchy, Command + C and Command + V copy and paste between the Mac and the guest.
- To send Command + Space and Command + Tab to the guest, turn on "Send Mac Shortcuts to the VM" and allow Vein under Accessibility.
- Control + Option + F is full screen, Control + Option + Q disconnects.
- The clipboard is shared only while the window is in front. What password managers mark as secret is sent only when you paste it.
