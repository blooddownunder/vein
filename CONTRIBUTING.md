# Contributing

Bug reports and pull requests are welcome.

- **Bugs:** say which server and client, their systems, and what you saw. Leave out keys: anyone with a key can control the computer.
- **Larger changes:** open an issue first.
- **Where code goes:** what every server needs belongs in `libs/server`, what every client needs in `libs/client`. A folder in `servers/` or `clients/` holds only what its system needs.
- **Protocol:** a change to `libs/common/wire.h` needs the same change in `docs/PROTOCOL.md`. Both ends read that header.
- **Other people's code:** keep it unchanged in `third_party/`, and add it to `THIRD-PARTY-NOTICES.md`. It must allow use under the MIT License.
- **NanoKVM:** keep Sipeed's GPL version 3 changes in the versioned patch under `servers/nanokvm/patches/`. Keep new files in the overlay and reusable Blood code in `libs/embedded/`. Run `./build.sh nanokvm` on x86-64 Linux to test this target.
- **Never commit** keys, `apple/local.env` or anything from `build/`.

Before a pull request, run:

```sh
(cd libs/codec && blood test)
./build.sh codec && ./build.sh qemu && ./build.sh drive
```

Say what you tested, and on which system. Your work is released under the MIT License except for changes to the GPL-licensed NanoKVM patch.
