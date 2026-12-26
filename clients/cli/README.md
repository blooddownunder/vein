# Command-line client

For Linux and Mac. On a Mac:

```sh
brew install sdl2 openssl@3 pkg-config
export PKG_CONFIG_PATH="$(brew --prefix openssl@3)/lib/pkgconfig"
./build.sh codec      # needs Blood: see its Get started section
./build.sh cli
build/vein --key vm.key HOST
```

Ctrl+Alt+F is full screen. Ctrl+Alt+Q quits. `--stats` prints rates.

This client gets tiles only: no video, sound or clipboard.
