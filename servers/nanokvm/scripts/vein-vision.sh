#!/bin/bash
# Run inside Sipeed's builder. Work as the SDK owner; keep the checkout read-only.
set -eo pipefail
export HOME=/home/build
mkdir -p "$HOME/NanoKVM/server"
cd "$HOME/NanoKVM"
mkdir -p support/sg2002
cp -r /src/support/sg2002/{additional,build,kvm_vision_test} support/sg2002/
cp -r /src/server/dl_lib server/
source "$HOME/MaixCDK/bin/activate"
cd support/sg2002
./build kvm_vision >&2
./build kvm_vision add_to_kvmapp >&2
cd ../../kvmapp/server/dl_lib
tar -cf - libkvm.so libkvm_mmf.so
