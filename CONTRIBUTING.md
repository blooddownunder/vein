# Contributing

Bug reports and pull requests are welcome.

- **Bugs:** say which server and client versions, their systems, and what you saw. Leave out keys, QR codes, private invitation links, browser launch URLs and device stores.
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
./build.sh linux && ./build.sh cli && ./build.sh access
tests/apple-session.sh  # Linux x86-64 with Docker
python3 -m unittest discover -s tests -v
```

The Swift session test uses the apps' connection store, keyboard layouts, session logic and C client against a loopback display. It substitutes an in-memory Keychain and omits device audio output and Metal rendering. Install `zxing-cpp-tools` to scan the Linux and VM terminal codes during the tests. CI uses the decoded invitations to pair the Swift client. Use `apple/package.sh check` on a Mac for the native SDK builds.

For the browser viewer, also follow [its build and test instructions](clients/web). With `build/swift/test-session` present, each browser test pairs both clients to one display, moves control, restarts the server and revokes the phone while the browser keeps watching.

After `tools/linux.sh`, run the packaged Linux checks in Docker:

- `tests/packages.sh` checks installation, upgrades, removal and the desktop permission dialog.
- `bash tests/upgrade.sh` verifies the published 0.1.1 archive, connects old and new programs to one another on a private Sway desktop and checks reconnect, input, sharing and revocation. To reuse an archive, pass the package folder and the path to `vein-0.1.1-linux-x86_64.tar.gz`, in that order.
- `bash tests/discovery.sh` runs the packaged viewer and 15 VM publishers on isolated IPv4, IPv6 and dual-stack networks without a gateway.

For the complete Linux installation and reconnection test, use an x86-64 Linux host with AVX2, KVM access, QEMU, Docker, Node, npm and `e2fsprogs` with tar input support (`mkfs.ext4 -d -`). Allow 4 GiB of guest memory and several GiB of scratch space. Replace the package path with `build` to test the output of `tools/linux.sh`.

```sh
npx playwright-core@1.66.1 install --only-shell chromium firefox
bash tests/desktop/run.sh build/candidates/v0.2.0
```

The test boots a fresh Debian 13 guest for each network configuration. It runs the desktop and laptop under separate accounts with an internal network and no external NIC. It installs both packages, scans a terminal QR, discovers the desktop, compares browser pixels with Sway captures, tests input and handover, interrupts the link and checks saved access after a restart. The test deletes its disks and image on exit. `tests/desktop/guest.sh` is the guest's boot service; never run it directly.

Keep test listeners private and run installer tests in disposable containers or guests. The [release guide](docs/RELEASING.md) covers signing and approvals.

For Windows, follow the installer job in the [build workflow](.github/workflows/build.yml) in a disposable guest. On an isolated QEMU guest with `-nic user,restrict=on,model=e1000e,net=192.0.2.0/24,ipv6=off` and no other NICs, add `-IsolatedDiscovery` to `tests/windows.ps1`. The installed viewer should find the service at `192.0.2.15:4900` and stop finding it once advertising is off.

Say what you tested, and on which system. Your work is released under the MIT License except for changes to the GPL-licensed NanoKVM patch.
