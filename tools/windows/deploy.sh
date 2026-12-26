#!/bin/sh
# Sends the sources to the development VM and builds the server there.
set -eu
cd "$(dirname "$0")/../.."
t=$(mktemp -d); trap 'rm -r "$t"' EXIT
tar -czf "$t/src.tgz" --exclude=.blood libs servers third_party assets/fonts VERSION
python3 tools/windows/put.py "$t/src.tgz" 'C:\dev\vein\src.tgz'
python3 tools/windows/put.py tools/windows/build-server.ps1 'C:\dev\vein\build-server.ps1'
python3 tools/windows/run.py 'C:\dev\vein\build-server.ps1'
