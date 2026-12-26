#!/bin/sh
# usage: bench_vein.sh CONTENT WxH [HZ] ; needs build/{veind,vein,flip,initrd.gz,vmlinuz}
cd "$(dirname "$0")/.."
D=/tmp/vm; mkdir -p $D; [ -f $D/key ] || build/veind --genkey $D/key
timeout 60 build/veind --key $D/key --dir $D --mode "$2@${3:-1000}" --threads ${THREADS:-1} --stats --listen 127.0.0.1 --port ${PORT:-4900} $OPTS >$D/d.log 2>&1 &
d=$!
sleep 0.5
tests/vm.sh vein "$1" "$2" 50 >$D/g.log 2>&1 &
g=$! r=
for i in $(seq 60); do grep -q READY $D/g.log 2>/dev/null && break; sleep 0.5; done
sleep 2
port=${PORT:-4900}
if [ -n "$LINK" ]; then # LINK="LOSS_PERCENT DELAY_US MBITS"
    build/relay 4901 $port $LINK 2>$D/r.log &
    r=$!
    port=4901; sleep 0.3
fi
timeout 40 build/vein --key $D/key --bench ${SECS:-8} --dump $D/dump 127.0.0.1:$port
build/check $D/dump "$1"
grep GUEST $D/g.log | tail -1; grep flush $D/d.log | sed -n '3p;6p'
# Stop only what this script started: other VMs on the host use the same process name.
kill $g; sleep 0.3; kill $d $r; wait 2>/dev/null
