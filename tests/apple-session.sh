#!/bin/bash
# Linux x86-64: compile the apps' Swift session code against the real C client.
# Only Apple system services (Keychain, Combine, audio output and video) are stubbed.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p build/swift
(
    cd build/swift
    "${CC:-cc}" -std=gnu11 -D_GNU_SOURCE -O2 -Wall -Wextra -I.. -I../../tests/shim \
        -I../../libs/client -I../../libs/common -c ../../tests/shim/decoder.c \
        ../../libs/client/{VeinCore,Sound}.c ../../libs/common/{crypt_ossl,seal}.c
)
cp libs/apple/Resources/keys.json build/swift/
# Keep this runnable even on builders that do not have a Swift toolchain.
# Swift 6.2.3, Ubuntu 24.04; the linked test runs on the host with OpenSSL 3.
docker run --rm --network none --user "$(id -u):$(id -g)" \
    -v "$PWD:/src:ro" -v "$PWD/build/swift:/src/build/swift" -w /src \
    -e HOME=/src/build/swift -e TMPDIR=/src/build/swift \
    swift@sha256:6dd90eb2359663a2cde8f03e9951f488b23134b3b8fce20e9dcb6cada75dd803 \
    swiftc -static-stdlib -import-objc-header libs/apple/Bridging.h -Ilibs/client \
    libs/apple/{Invitation,ConnectionStore,KeyMap,RemoteSession}.swift tests/Session.swift \
    build/swift/{decoder,VeinCore,Sound,crypt_ossl,seal}.o build/libvein_core.a \
    -Xlinker -l:libcrypto.so.3 -o build/swift/test-session
