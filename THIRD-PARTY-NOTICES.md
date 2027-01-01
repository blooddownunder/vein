# Third-party notices

Vein is released under the MIT License (see `LICENSE`) with the NanoKVM exception below. It contains, or is built from, the works below.

## NanoKVM target

- The patch `servers/nanokvm/patches/nanokvm-2.5.4.patch` modifies [Sipeed NanoKVM 2.5.4](https://github.com/sipeed/NanoKVM/tree/d8553cf40b476c7d1b3398dbd2a9ccc21cc07cec). The patch and resulting modified application are under the GNU General Public License version 3. See [the licence](servers/nanokvm/LICENSE-NanoKVM). Changes by Upcastr, December 2026: HEVC capture, Vein streaming, device and account pairing, multi-viewer access, discovery, embedded website, USB audio and input handling.
- The compiler patch modifies [Blood 0.0.30](https://github.com/anomalyco/blood/tree/c28f09053cb2fdabfd3bd6ee6aa8222ad3614309), MIT, Copyright (c) 2026 Anomaly. It adds a RISC-V static library target. The embedded Vein library is MIT.
- The NanoKVM build uses [go-qrcode](https://github.com/skip2/go-qrcode) for QR codes. The package contains its licence, the Vein and Blood licences and the NanoKVM GPL. The hardware SDK libraries are supplied by the board.

## In the source and in what we ship

| Work | Where | Licence |
|---|---|---|
| [Blood](https://github.com/anomalyco/blood) runtime and standard library | Compiled into every build of `libs/codec/`: server, apps | MIT, Copyright (c) 2026 Anomaly |
| [libva](https://github.com/intel/libva) headers | `third_party/va/`, unchanged | MIT, Copyright (c) 2007-2024 Intel Corporation, (c) 2009 Splitted-Desktop Systems. The text is in each file |
| [libei](https://gitlab.freedesktop.org/libinput/libei) 1.3.901 | Compiled into the Linux desktop server in the Debian and portable packages. A source build can use the system library | MIT, Copyright © 2008-2011 Kristian Høgsberg, 2010-2011 Intel Corporation, 2012-2013 Collabora, Ltd., 2013-2015 and 2020-2024 Red Hat, Inc. |
| [QR Code generator](https://www.nayuki.io/page/qr-code-generator-library) 1.8.0 | `third_party/qrcodegen/`, unchanged. In the VM host server, Linux desktop and Windows app | MIT, Copyright (c) Project Nayuki. The text is in each file |
| [SampleTextureCatmullRom](https://gist.github.com/TheRealMJP) | The enlarging filter in `libs/apple/Shaders.metal` | MIT, Copyright (c) 2019 MJP |
| [Inigo Quilez's articles](https://iquilezles.org/articles/) | `drop` (his `sdUnevenCapsule`) and `smin` in `libs/apple/Blood.metal`, `servers/windows/app/bleed.hlsl` and `apple/icon.swift` | MIT, as his articles page states for code snippets. Copyright Inigo Quilez |
| [xkeyboard-config](https://gitlab.freedesktop.org/xkeyboard-config/xkeyboard-config) layouts and [libX11](https://gitlab.freedesktop.org/xorg/lib/libx11) Compose tables | `libs/apple/Resources/keys.json` is made from them by `tools/keymap/gen.c` | MIT and close relatives. Full notices: `licenses/xkeyboard-config.txt`, `licenses/libX11.txt` |
| [Wayland protocols](https://gitlab.freedesktop.org/wayland/wayland-protocols) and [wlroots protocols](https://gitlab.freedesktop.org/wlroots/wlr-protocols) | `third_party/wayland-protocols/`, unchanged. The Linux desktop server is built from them | MIT. Copyright 2008-2011 Kristian Høgsberg, 2010-2013 Intel Corporation, 2012-2013 Collabora, Ltd., 2018 Purism SPC, 2018 and 2024 Simon Ser, 2018 Ilia Bozhinov, 2019 Ivan Molodetskikh, 2019 Josef Gajdusek, 2020 Isaac Freund, 2019 and 2021-2023 Andri Yngvason, 2022 wb9688, 2023 i509VCB, 2024 Neal Gompa. The text is in each file |
| [Omarchy](https://github.com/basecamp/omarchy) | The names of its shortcuts, in `libs/apple/Resources/shortcuts.json` | MIT, Copyright (c) David Heinemeier Hansson |
| [Anton](https://github.com/googlefonts/AntonFont) font | Apps | **SIL Open Font License 1.1**, Copyright 2020 The Anton Project Authors. Text beside the font files |
| [OpenMono](https://github.com/anomalyco) font, built on Iosevka | Apps | **SIL Open Font License 1.1**, Copyright (c) 2015-2026 Renzhi Li, (c) 2025 Ahmed Hatem, (c) 2026 Anomaly. Text beside the font files |

The fonts stay under the Open Font License: they can be shipped with MIT software, but not sold by themselves or relicensed.

The table of key numbers in `libs/common/keymap.h` and `libs/apple/KeyMap.swift` pairs the USB HID standard with Linux's input interface. The same pairs are in SDL (zlib licence) and in Linux itself.

## Used from the system, not shipped

| Work | Used by | Licence |
|---|---|---|
| OpenSSL 3 (libcrypto) | Server, desktop test client | Apache 2.0 |
| libva and its graphics drivers | Server, loaded while it runs, if present | MIT, some drivers partly BSD |
| Linux interface headers (`linux/virtio_*.h`, `linux/input.h`) | Building the server | BSD, or GPL 2 with the exception for programs that use the kernel's interface |
| SDL 2 | Desktop test client | zlib |
| libxkbcommon | Linux desktop server, `tools/keymap/gen.c` | MIT |
| libwayland-client, PipeWire | Linux desktop server | MIT |
| libsystemd (D-Bus) | Linux desktop server | LGPL 2.1 or later, linked as a shared library |
| QEMU, libvirt | Separate programs that talk to the server over sockets | GPL 2, LGPL 2.1 |
| wl-clipboard | Separate program that the guest's clipboard agent runs | GPL 3 |
| Windows' own libraries | Windows server and app. The C runtime from Microsoft's build tools is inside the programs | Microsoft's licence terms, which allow shipping it this way |
| Apple's frameworks | Apps | Apple's SDK terms |

## Tests only

`tests/spice_bench.c` links spice-gtk (LGPL 2.1). `tests/mkinitrd.sh` packs a Linux kernel and BusyBox (GPL 2) into `build/`. **Do not publish `build/`.** If a package ever contains OpenSSL or one of these, its own licence text must go with it.

## MIT License text

For the works marked MIT above:

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.

## Browser viewer: Go, golang.org/x/net and golang.org/x/sys

Copyright 2009 The Go Authors.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are
met:

   * Redistributions of source code must retain the above copyright
notice, this list of conditions and the following disclaimer.
   * Redistributions in binary form must reproduce the above
copyright notice, this list of conditions and the following disclaimer
in the documentation and/or other materials provided with the
distribution.
   * Neither the name of Google LLC nor the names of its
contributors may be used to endorse or promote products derived from
this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
"AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

## Browser viewer: Gorilla WebSocket

Copyright (c) 2013 The Gorilla WebSocket Authors. All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

  Redistributions of source code must retain the above copyright notice, this
  list of conditions and the following disclaimer.

  Redistributions in binary form must reproduce the above copyright notice,
  this list of conditions and the following disclaimer in the documentation
  and/or other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
