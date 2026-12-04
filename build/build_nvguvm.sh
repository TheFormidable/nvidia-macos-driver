#!/bin/bash
# build_nvguvm.sh <ogkm tree> <out>: NVGUVM.kext (macOS 15, x86_64), the separate UVM device (kexts/NVGUVM): NVIDIA's
# nvidia-uvm (kernel-open/nvidia-uvm of the same tree, MIT, compiled unmodified by uvm_port_check.sh over lkc), lkc,
# NVGUVM's C side and its IOKit side. It reaches the RM only through NVRM's table (kexts/NVRM/nvrm_uvm_abi.h), so it
# links against no NVIDIA archive and imports no NVIDIA symbol; the RM headers it compiles with must come from the same
# built open-gpu-kernel-modules tree as the NVRM it runs on (NVGUVM compares the RM version and every RM structure size
# with NVRM's at start, and does not start on a difference).
#   <ogkm>  the built open-gpu-kernel-modules tree, e.g. .../rm620/ogkm-620.70.06
#   <out>   a new directory; an existing one is replaced
# Builds only: loading the kext is a separate, explicit step.
set -uo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); BASE=$(cd "$HERE/.." && pwd)
OGKM=$(cd "${1:?built open-gpu-kernel-modules tree}" && pwd); OUT=${2:?output directory}
SRC="$BASE/kexts/NVGUVM"; NVRMSRC="$BASE/kexts/NVRM"; NV="$OGKM/src/nvidia"
rm -rf "$OUT"; mkdir -p "$OUT/NVGUVM.kext/Contents/MacOS"; OUT=$(cd "$OUT" && pwd)
SDK=$(xcrun --show-sdk-path); KHDR="$SDK/System/Library/Frameworks/Kernel.framework/Headers"; KLIB="$SDK/usr/lib"
RMINC=( -I"$NV/arch/nvalloc/unix/include" -I"$NV/arch/nvalloc/common/inc" -I"$NV/arch/nvalloc/common/inc/gsp"
  -I"$OGKM/src/common/sdk/nvidia/inc" -I"$OGKM/src/common/sdk/nvidia/inc/hw" -I"$OGKM/src/common/inc"
  -I"$OGKM/src/common/shared/inc" -I"$NV/inc" -I"$NV/inc/os" -I"$NV/inc/kernel" -I"$NV/kernel/inc" -I"$NV/interface"
  -I"$OGKM/src/common/nvlink/interface" -I"$OGKM/src/common/inc/swref" -I"$OGKM/src/common/inc/swref/published"
  -I"$NV/inc/libraries" -I"$NV/src/libraries" -I"$NV/generated" -I"$NV/src/mm/uvm/interface"
  -I"$OGKM/src/common/uproc/os/libos-v2.0.0/include" -I"$OGKM/src/common/uproc/os/common/include"
  -I"$OGKM/src/common/inc/displayport" -I"$OGKM/src/common/nvlink/inband/interface" )
[ -f "$NV/_out/Darwin_x86_64/compile_cmds.sh" ] || { echo "STOP: $OGKM is not a built RM tree (build_rm620.sh)"; exit 1; }
# the -D flags of the RM's own compile command, as build_nvrm.sh takes them
RMDEFS=(); while read -r d; do RMDEFS+=("$d"); done < <(head -1 "$NV/_out/Darwin_x86_64/compile_cmds.sh" | tr ' ' '\n' | grep -E '^-D' | sed -e 's/"//g' | grep -v -E '^-D(NVRM|_LANGUAGE_C)$')
CFLAGS=( -arch x86_64 -fapple-kext -mkernel -nostdinc -I"$KHDR" -I"$SRC" -I"$NVRMSRC" "${RMINC[@]}"
  -DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT "${RMDEFS[@]}"
  -mmacosx-version-min=15.0 -g0 -ffile-prefix-map="$BASE"=driver -ffile-prefix-map="$OGKM"=nvidia -ffile-prefix-map="$HOME"=/build
  -std=c++17 -fno-rtti -fno-exceptions -fno-builtin -fno-common -Wall -Wno-unused-parameter -Wno-unused-function -O2 )
# nvidia-uvm, lkc and NVGUVM's C side; every source must compile
bash "$HERE/uvm_port_check.sh" "$OGKM" "$OUT/uvm" > "$OUT/uvm.txt" 2>&1 || { echo "STOP: nvidia-uvm / lkc did not compile"; grep FAIL "$OUT/uvm.txt" | head; exit 1; }
UVMOBJ=( "$OUT"/uvm/obj/*.o )
[ "${#UVMOBJ[@]}" -gt 100 ] || { echo "STOP: only ${#UVMOBJ[@]} objects from uvm_port_check.sh"; exit 1; }
xcrun clang++ "${CFLAGS[@]}" -c "$SRC/NVGUVM.cpp" -o "$OUT/NVGUVM.o" 2> "$OUT/NVGUVM.err" \
  || { echo "STOP: NVGUVM.cpp did not compile"; grep error "$OUT/NVGUVM.err" | head; exit 1; }
bash "$HERE/warn_ceiling.sh" nvguvm "$(grep -c ': warning:' "$OUT/NVGUVM.err")" "$OUT/NVGUVM.err" || exit 4
xcrun clang++ -arch x86_64 -mmacosx-version-min=15.0 -fapple-kext -nostdlib -Xlinker -kext "$OUT/NVGUVM.o" "${UVMOBJ[@]}" \
  -L"$KLIB" -lkmodc++ -lkmod -lcc_kext -o "$OUT/NVGUVM.kext/Contents/MacOS/NVGUVM" 2> "$OUT/link.err" \
  || { echo "STOP: link failed"; head "$OUT/link.err"; exit 1; }
bash "$HERE/warn_ceiling.sh" nvguvm-link "$(grep -v 'built for newer' "$OUT/link.err" | grep -c 'warning')" "$OUT/link.err" || exit 4
cp "$SRC/Info.plist" "$OUT/NVGUVM.kext/Contents/Info.plist"
# kmod_info named like the bundle: without it OpenCore refuses the kext and no collection can start it
# (read whole, not through grep -q: with pipefail an early grep exit fails nm/strings with SIGPIPE on a large binary)
xcrun nm "$OUT/NVGUVM.kext/Contents/MacOS/NVGUVM" > "$OUT/symbols.txt"
grep -q ' D _kmod_info$' "$OUT/symbols.txt" || { echo "STOP: no kmod_info"; exit 1; }
xcrun strings -a "$OUT/NVGUVM.kext/Contents/MacOS/NVGUVM" > "$OUT/strings.txt"
grep -qx com.nullmoth.NVGUVM "$OUT/strings.txt" || { echo "STOP: kmod name is not the bundle id"; exit 1; }
xcrun nm -u "$OUT/NVGUVM.kext/Contents/MacOS/NVGUVM" > "$OUT/imports.txt"
# Not a single NVRM or NVIDIA symbol may be imported: the RM is reached through NVRM's table only, and nvidia-uvm's
# own symbols (uvm_*, nv_*, nvUvmInterface*) must all be defined inside the kext.
if grep -E '^ *_(rm_|nvGpuOps|nvUvmInterface|nv_|uvm_|nvguvm_|lkc_|os_(alloc|free|map|unmap|get|acquire|release))' "$OUT/imports.txt"; then
  echo "STOP: NVGUVM imports NVIDIA or unresolved own symbols"; exit 1; fi
bash "$HERE/check_kext_libraries.sh" "$OUT/NVGUVM.kext" || exit 1
xcrun strip -S "$OUT/NVGUVM.kext/Contents/MacOS/NVGUVM"
chmod 755 "$OUT/NVGUVM.kext/Contents/MacOS/NVGUVM"
xattr -cr "$OUT/NVGUVM.kext"
codesign --force --sign - "$OUT/NVGUVM.kext" >/dev/null 2>&1 && codesign --verify --strict "$OUT/NVGUVM.kext" || { echo "STOP: codesign"; exit 1; }
echo "NVGUVM $(shasum -a 256 "$OUT/NVGUVM.kext/Contents/MacOS/NVGUVM" | cut -c1-16) $(stat -f %z "$OUT/NVGUVM.kext/Contents/MacOS/NVGUVM") B from $(git -C "$BASE" rev-parse --short HEAD 2>/dev/null)"
