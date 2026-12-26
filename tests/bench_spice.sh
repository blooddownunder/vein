#!/bin/sh
# usage: [COMP=off STREAM=off] bench_spice.sh CONTENT WxH
cd "$(dirname "$0")/.."
D=/tmp/vm; mkdir -p $D; : >$D/g.log
tests/vm.sh spice "$1" "$2" 55 >$D/g.log 2>&1 &
g=$!
for i in $(seq 60); do grep -q READY $D/g.log 2>/dev/null && break; sleep 0.5; done
sleep 2
build/spice_bench ${SECS:-8} 2>/dev/null
grep -E "MODE|GUEST" $D/g.log | sed -n '1p;$p'
# Stop only the VM this script started.
kill $g; wait 2>/dev/null
