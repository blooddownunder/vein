#!/bin/sh
# Builds a test guest: build/vmlinuz and build/initrd.gz. $1 is an unpacked Ubuntu kernel.
set -eu
cd "$(dirname "$0")/../build"
k=$1
v=$(ls "$k/lib/modules")
rm -rf ird && mkdir -p ird/bin ird/dev ird/proc ird/sys
cp "$k/boot/vmlinuz-$v" vmlinuz
cp "$(command -v busybox)" ird/bin/busybox
cp flip ird/bin/
for m in drivers/virtio/virtio_dma_buf drivers/gpu/drm/virtio/virtio-gpu drivers/virtio/virtio_input; do
    zstd -dqf "$k/lib/modules/$v/kernel/$m.ko.zst" -o "ird/$(basename $m).ko"
done
cat >ird/init <<'I'
#!/bin/busybox sh
/bin/busybox mkdir -p /dev /proc /sys
/bin/busybox mount -t proc proc /proc
/bin/busybox mount -t devtmpfs dev /dev
/bin/busybox mount -t sysfs sys /sys
for m in virtio_dma_buf virtio-gpu virtio_input; do /bin/busybox insmod /$m.ko; done
/bin/busybox sleep 1
t=$(/bin/busybox sed -n 's/.*flip=\([a-z]*\).*/\1/p' /proc/cmdline)
/bin/flip ${t:-text}
/bin/busybox poweroff -f
I
chmod +x ird/init
(cd ird && find . | cpio -o -H newc --quiet | gzip -1) >initrd.gz
rm -rf ird
