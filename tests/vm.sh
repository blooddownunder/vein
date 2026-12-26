#!/bin/sh
# Runs the test guest. usage: vm.sh vein|spice CONTENT WxH SECONDS
set -eu
cd "$(dirname "$0")/../build"
D=${D:-/tmp/vm}
accel=tcg,thread=multi; cpu=max
[ -w /dev/kvm ] && accel=kvm && cpu=host
w=${3%x*}; h=${3#*x}; h=${h%@*}
case $1 in
vein) disp="-display none
  -chardev socket,id=cg,path=$D/gpu.sock -device vhost-user-gpu-pci,chardev=cg
  -chardev socket,id=ck,path=$D/keyboard.sock -device vhost-user-input-pci,chardev=ck
  -chardev socket,id=ct,path=$D/tablet.sock -device vhost-user-input-pci,chardev=ct" ;;
spice) disp="-spice port=5930,addr=127.0.0.1,disable-ticketing=on,image-compression=${COMP:-off},streaming-video=${STREAM:-off}
  -device virtio-gpu-pci,xres=$w,yres=$h -device virtio-keyboard-pci -device virtio-tablet-pci" ;;
esac
exec timeout "$4" qemu-system-x86_64 -accel $accel -cpu $cpu -smp 1 -m ${MEM:-1024} -vga none -nodefaults -no-reboot \
    -object memory-backend-memfd,id=mem,size=${MEM:-1024}M,share=on -machine q35,memory-backend=mem \
    -kernel vmlinuz -initrd initrd.gz -append "console=ttyS0 quiet fbcon=map:9 flip=$2" -serial stdio $disp
