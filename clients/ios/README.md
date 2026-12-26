# Vein for iPhone (client)

Needs iOS 26. Set up `apple/` as [apple/README.md](../../apple/README.md) says. Then `apple/deploy.sh DEVICE-UDID` builds, signs and installs the app over Wi-Fi.

Scan the code that a computer shows with the Camera, and Vein asks whether to add it. The "..." menu has two live panels: Bandwidth (rate, tiles against video, round trip, resends) and Compression and fps (what each part of the screen uses, compression ratio, frame rates, encode and decode time).

For [NanoKVM 2.5.4](../../servers/nanokvm), open **Settings → Vein Remote** on the board’s website. Scan the QR code or tap **Open in Vein Remote** on the iPhone. For sound, enable USB audio on the board, select it as the computer’s output and enable **Sound** in the app.
