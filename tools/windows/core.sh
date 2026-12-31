#!/bin/sh
# Builds the codec in the development VM and runs its tests. "core.sh setup" installs the build tools first, which a new VM needs once.
set -eu
cd "$(dirname "$0")/../.."
python3 tools/windows/run.py 'New-Item -ItemType Directory -Force C:\dev\vein | Out-Null'
if [ "${1:-}" = setup ]; then
    python3 tools/windows/put.py tools/windows/setup.ps1 'C:\dev\setup.ps1'
    python3 tools/windows/run.py 'C:\dev\setup.ps1'
fi
t=$(mktemp -d); trap 'rm -r "$t"' EXIT
tar -czf "$t/stage.tgz" --exclude=.blood libs/codec tests/bench/codec_bench.c tools/windows/codec.ps1 tools/windows/static-clang.c
python3 tools/windows/put.py "$t/stage.tgz" 'C:\dev\vein\stage.tgz'
python3 tools/windows/put.py tools/windows/build-core.ps1 'C:\dev\vein\build-core.ps1'
python3 tools/windows/run.py 'Stop-Service Vein -ea 0; C:\dev\vein\build-core.ps1; Start-Service Vein -ea 0'
