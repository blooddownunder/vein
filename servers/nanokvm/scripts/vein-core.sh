#!/bin/bash
# Run on a Linux host with the RV64-capable Blood compiler and matching std-store.
set -euo pipefail
cd "$(dirname "$0")/.."
root=$PWD
out=$root/build/vein/native
src=$root/support/sg2002/vein
blood=${BLOOD:-blood}
cd "$src"
case ${1:-host} in
  host)
    arch=$(go env GOHOSTARCH)
    target=()
    env -u BLOOD_VERIFY "$blood" test
    "$blood" check
    "$blood" lint
    ;;
  riscv64) arch=riscv64; target=(--target riscv64-unknown-linux-musl) ;;
  *) echo "usage: $0 [host|riscv64]" >&2; exit 2 ;;
esac
dest=$out/$arch
mkdir -p "$dest"
"$blood" build nano "${target[@]}" --opt 2 --lto off --emit staticlib \
    --emit-header "$dest/nano.h" -o "$dest/libnano.a"
if [[ ${1:-host} == host ]]; then
  cc -O2 -I"$dest" -I"$src" "$root/scripts/vein-smoke.c" "$root/server/service/vein/native.c" \
    "$dest/libnano.a" -lm -lpthread -ldl -o "$dest/smoke"
  "$dest/smoke" > "$out/host.bin"
else
  # Reject mixed-arch archives, soft-float objects and LLVM bitcode.
  count=$(ar t "$dest/libnano.a" | wc -l)
  LC_ALL=C readelf -hA "$dest/libnano.a" | awk -v count="$count" '
    /Class:.*ELF64/ { elf++ }
    /Machine:.*RISC-V/ { rv++ }
    /Flags:.*double-float ABI/ { hard++ }
    /Tag_RISCV_arch:/ {
      arch=$2
      gsub(/[0-9]+p[0-9]+/, "", arch)
      if (arch ~ /^"rv64i_m_a_f_d_c(_(zicsr|zifencei|zmmul|zaamo|zalrsc|zca|zcd))*"$/) gc++
    }
    END { if (!count || elf != count || rv != count || hard != count || gc != count) exit 1 }
  '
  # The T-Head GCC 10 SDK linker predates the split Z extensions. Leave the
  # original archive intact; only remove the optional ISA attributes for it.
  "${LLVM_OBJCOPY:-llvm-objcopy}" --remove-section=.riscv.attributes \
    "$dest/libnano.a" "$dest/libnano-sdk.a"
fi
