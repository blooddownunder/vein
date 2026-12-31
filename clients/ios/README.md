# Vein for iPhone (client)

Requires iOS 26. Use the [download page](https://blooddownunder.dev/vein/#downloads) to check TestFlight or App Store availability. To install from the Apple source ZIP or a checkout, follow the [Apple build instructions](../../apple/README.md). Run `bash apple/quickstart.sh iphone` on an Apple silicon Mac, select your signing team and iPhone in Xcode, then choose **Product → Run**.

1. On the computer, choose **Pair a device**. Use a new code for this iPhone, even if you paired a laptop already.
2. Tap **Scan code** in Vein, scan with the iPhone Camera or paste a private invitation. Check the address and access level. Choose **Add and connect** within five minutes. Allow Local Network access.
3. Tap the saved computer to return. If another device is using it, choose **View only** to watch, or **Take over** to move control here. Viewers can hear sound but cannot send input or paste.

The device key stays in Keychain. If interrupted, tap **Finish pairing** before requesting a new code. When you replace an existing pairing, the original stays available until the new one authenticates. Swipe a computer to edit its address or remove the local entry. Revoke it separately on the sharing computer.

**Nearby** lists advertised displays. Expand a display to scan or paste its invitation, or open a matching saved connection. Confirm any address difference with the owner first. The app tries multiple IPv6 and IPv4 addresses for a host name. If you lose Wi-Fi, it retries briefly without taking control from anyone. **Nearby** also includes connection help and an update check.

While watching, pinch to zoom and pan to follow the remote pointer. If your invitation permits control, use **… → Request control** to return to controlling the screen. If someone else has control, you can still choose whether to take over. Input waits for a picture, including after a resolution change.

The **…** menu has two live panels: Bandwidth (rate, tiles against video, round trip, resends) and Compression and fps (screen regions, compression ratio, frame rates, encode and decode time).

For [NanoKVM 2.5.4](../../servers/nanokvm), open **Settings → Vein Remote** on the board’s website. Scan the QR code or tap **Open in Vein Remote** on the iPhone. For sound, enable USB audio on the board, select it as the computer’s output and enable **Sound** in the app.
