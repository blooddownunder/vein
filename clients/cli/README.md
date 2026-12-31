# Command-line client

For Linux and Mac. For a graphical connection list on Linux, use the [browser viewer](../web). The Linux desktop package installs the SDL client as `vein-client` to keep `vein` available for managing VMs. In the portable archive the client is `./vein`.

## Pair once

Use a private file containing just the invitation token (64 hexadecimal characters). For example, on a Linux desktop server run `umask 077` and then `vein-server invite Laptop > laptop.invite`. Transfer that file privately. For a full `vein://` invitation link use the browser or Apple app instead.

```sh
vein-client --pair laptop.invite --key laptop.key HOST:4900
```

Start within five minutes. The client creates a new private key file before claiming the invitation. Keep it private and remove `laptop.invite` after pairing. To reconnect or resume interrupted pairing, omit `--pair`:

```sh
vein-client --key laptop.key HOST:4900
```

Add `--view-only` to watch without control. On displays that send pointer updates, you can follow the remote pointer. If a controller is already connected, `--take-over` explicitly moves control to this device when permitted. The server enforces the invitation's role. A saved 0.1.1 shared key still works with `--key` until revoked.

Use `[IPv6]:PORT` for IPv6. For a host name, the client tries multiple IPv6 and IPv4 addresses if necessary. If it connects but shows no picture, check the selected display, sharing permission or VM display driver. Input pauses until pixels arrive, including after resolution changes. `--dump FILE` saves the last received picture on exit and fails if no picture arrived.

## Build on a Mac

```sh
brew install sdl2 openssl@3 pkg-config
export PKG_CONFIG_PATH="$(brew --prefix openssl@3)/lib/pkgconfig"
./build.sh codec      # needs Blood: see its Get started section
./build.sh cli
build/vein --key vm.key HOST
```

Ctrl+Alt+F is full screen. Ctrl+Alt+Q quits. `--stats` prints rates.

This client gets tiles only: no video, sound, clipboard or NanoKVM display.
