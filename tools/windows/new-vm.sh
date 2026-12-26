#!/bin/sh
# Makes the development VM vein-win-dev from Microsoft's evaluation image, without questions.
# usage: new-vm.sh WINDOWS.iso VIRTIO-WIN.iso PASSWORDFILE FOLDER    (the folder gets the disk)
set -eu
win=$1 drv=$2 pw=$3 dir=$4 here=$(cd "$(dirname "$0")" && pwd)
command -v xorriso >/dev/null
if virsh dominfo vein-win-dev >/dev/null 2>&1 || [ -e "$dir/vein-win-dev.qcow2" ]; then echo "vein-win-dev exists"; exit 1; fi
t=$(mktemp -d); trap 'rm -r "$t"' EXIT
(umask 077; mkdir "$t/a"; python3 -c 'import sys;print(open(sys.argv[1]).read().replace("@PASSWORD@",open(sys.argv[2]).read().strip()),end="")' "$here/autounattend.xml" "$pw" > "$t/a/autounattend.xml")
xorriso -as mkisofs -quiet -V ANSWERS -J -r -o "$dir/answers.iso" "$t/a"
chmod 600 "$dir/answers.iso"
qemu-img create -q -f qcow2 "$dir/vein-win-dev.qcow2" 100G
virt-install --name vein-win-dev --description "Vein: Windows server development. A clean Windows 11 evaluation" --os-variant win11 \
    --memory 12288 --vcpus 8,sockets=1,cores=8,threads=1 --cpu host-passthrough \
    --boot uefi,firmware.feature0.name=secure-boot,firmware.feature0.enabled=yes,firmware.feature1.name=enrolled-keys,firmware.feature1.enabled=yes \
    --tpm backend.type=emulator,backend.version=2.0,model=tpm-crb \
    --disk "path=$dir/vein-win-dev.qcow2,bus=sata,discard=unmap,boot.order=1" \
    --disk "path=$win,device=cdrom,bus=sata,boot.order=2" --disk "path=$drv,device=cdrom,bus=sata" --disk "path=$dir/answers.iso,device=cdrom,bus=sata" \
    --network network=default,model=virtio --video virtio --graphics spice,listen=127.0.0.1 --sound ich9 \
    --channel unix,target.type=virtio,target.name=org.qemu.guest_agent.0 --noautoconsole --wait 0
# "Press any key to boot from CD"
for i in 1 2 3 4 5 6 7 8; do virsh send-key vein-win-dev KEY_ENTER >/dev/null 2>&1 || true; sleep 1; done
