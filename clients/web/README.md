# Browser viewer for Windows and Linux

Open **Vein Remote** on the computer you want to connect from. A small local app opens a tab in your default browser. It speaks Vein's UDP protocol directly to the other computer. You can use the viewer without installing a sharing service or an extension.

## Install

Choose the [release files](https://github.com/blooddownunder/vein/releases) for 0.2.0 and check their SHA-256 against `SHA256SUMS.txt`.

- **Windows:** open **Vein Remote** from Start if you installed the MSI. For a viewer-only install, extract the Windows viewer ZIP and open `VeinViewer.exe`.
- **Linux:** use `bash vein-setup.sh viewer` from your download directory as your ordinary user. Open **Vein Remote** or run `~/.local/bin/vein-viewer`. The desktop `.deb` also installs `vein-viewer`.

Use a current desktop browser with WebAssembly SIMD. NanoKVM additionally needs HEVC decoding through WebCodecs. Browser and operating system support vary. This viewer supports a keyboard, pointer, wheel and full screen. Some system shortcuts stay local. Use a native Apple client for sound or clipboard features.

## Pair and return

1. On the sharing computer, create a new invitation for this laptop. Linux: `vein-setup pair --device Laptop --link`. VM host: `sudo vein pair 104 --device Laptop --link`. Substitute your VM ID or name.
2. In Vein Remote choose **Pair a computer**. Paste the private `vein://` link and choose **Review link**. Confirm the name, address and access, then **Pair and connect**. An unused invitation expires in five minutes. No public website needs the link.
3. Click **Connect** or **View** beside a saved display next time. If interrupted during enrollment, try **Finish pairing** first. A live session retries a dropped network connection up to three times. You can choose **Reconnect** immediately.
4. If another device controls the display, choose **View only** to watch alongside it or **Take over** to disconnect that controller. If you have control permission, **Request control** lets you switch back from watching. You must choose **Take over** again if someone else has control. **Disconnect** leaves the computer saved.

**Find nearby** looks for optional `_vein._udp` announcements on your LAN. A computer can advertise both IPv4 and IPv6. If one saved connection matches, **Connect saved** or **View saved** uses your saved address. Discovery never changes it. For a new device, choose **Pair** and check the address in the invitation. If nothing appears, check sharing and the firewall, or simply paste a link. Use **Check for updates** to compare the installed version with GitHub’s latest public release.

Use **Edit** to rename a computer or update its address without losing the pairing. Confirm a new address with the owner first. Include the port, for example `desk.local:4900` or `[fd00::2]:4900`. For a host name, the viewer tries multiple IPv4 and IPv6 addresses if necessary.

The viewer waits for the first picture before accepting input, including after a resolution change. While watching, you can follow the remote pointer on displays that report it. Use **Ctrl+Alt+F** for full screen and **Ctrl+Alt+Q** to disconnect.

## Privacy

The helper listens on a random port on `127.0.0.1`. It checks the browser origin and a private launch token. It serves its own assets, including the Blood decoder. The program closes shortly after the last tab closes. Launch it again to reconnect; keep the local launch URL private.

On Windows, the helper protects saved connections with your Windows account's Data Protection API (DPAPI) under `%LOCALAPPDATA%\Vein Remote\viewer`. On Linux it uses owner-only files in `$XDG_CONFIG_HOME/Vein Remote/viewer` (normally `~/.config/Vein Remote/viewer`). Keep your profile and backups private. **Forget** removes a local record. Revoke the device on the sharing computer to end its access. Use Vein on trusted networks only.

## Build and test

Use Blood 0.0.29, Go 1.25 or later, Clang and LLVM's `wasm-ld`. `./build.sh web` embeds the WebAssembly module, user interface and fonts in `build/vein-viewer`. Set `BLOOD_WASM_LD` to select a specific linker. Use `--no-open` to print a private launch URL in a terminal.

On Linux with Playwright Core and Chromium installed:

```sh
(cd clients/web && go test -race ./... && go vet ./...)
./build.sh codec
./build.sh qemu
./build.sh access
./build.sh web
node tests/web.cjs
```

`VEIN_BROWSER=firefox` and `VEIN_BROWSER=webkit` select the other Playwright engines. `BROWSER_PATH` selects an existing executable; `CHROME_PATH` also works for Chromium. The integration test uses loopback, isolated configuration directories and a synthetic display.

To check actual HEVC decoding, run `bash tests/hdmi/run.sh build/candidates/v0.2.0` on Linux with the matching Linux archive, NanoKVM source archive and its `.sha256` in that directory. It needs Playwright WebKit, GStreamer’s `h265parse` and `avdec_h265` plugins, FFmpeg with libx265, Go and Blood. `WEBKIT_PATH` can override the WebKit executable. The test uses a temporary NanoKVM server built from the packaged source, drops video and a repair request, and checks the displayed colours, keyboard input, simultaneous viewing and saved reconnect.
