#!/bin/bash
# uvm_port_check.sh <ogkm tree> <out> [file.c ...]: compiles NVIDIA's nvidia-uvm sources (kernel-open/nvidia-uvm, MIT)
# unmodified, for the macOS kernel, over NVGUVM's Linux kernel layer (kexts/NVGUVM/lkc). Compile only; nothing links or
# loads. The sources are copied byte for byte into <out>/src and their sha256 compared with the tree's; the Linux layer
# replaces only what the Linux kernel itself provides (linux/*.h, asm/*.h, conftest.h, nv-linux.h and the other
# kernel-open/common/inc headers that wrap the Linux kernel).
#   no file given: every source in nvidia-uvm-sources.Kbuild
# Prints one line per file (ok / FAIL with its error count) and a total; each file's diagnostics are in <out>/log.
set -uo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); BASE=$(cd "$HERE/.." && pwd)
OGKM=$(cd "${1:?open-gpu-kernel-modules tree}" && pwd); OUT=${2:?output directory}; shift 2
UVM="$OGKM/kernel-open/nvidia-uvm"; COMMON="$OGKM/kernel-open/common/inc"; LKC="$BASE/kexts/NVGUVM/lkc"
[ -f "$UVM/nvidia-uvm-sources.Kbuild" ] || { echo "STOP: no kernel-open/nvidia-uvm in $OGKM"; exit 1; }
mkdir -p "$OUT/src" "$OUT/log" "$OUT/obj"; OUT=$(cd "$OUT" && pwd)
# The upstream files, unmodified. uvm_linux.h stays: it only chooses between Linux kernel features (conftest.h).
rsync -a --delete "$UVM/" "$OUT/src/" || exit 1
(cd "$UVM" && find . -type f \( -name '*.c' -o -name '*.h' \) -print0 | sort -z | xargs -0 shasum -a 256) > "$OUT/upstream.sha"
(cd "$OUT/src" && shasum -a 256 -c --quiet "$OUT/upstream.sha") || { echo "STOP: the copied sources differ"; exit 1; }
# kernel-open/common/inc, without the headers lkc writes in their place (a header of common/inc includes its siblings
# from its own directory first, so lkc's can stand in only where NVIDIA's are absent).
rsync -a --delete "$COMMON/" "$OUT/common/" || exit 1
for h in "$LKC"/include/*.h; do rm -f "$OUT/common/$(basename "$h")"; done
SDK=$(xcrun --show-sdk-path); KHDR="$SDK/System/Library/Frameworks/Kernel.framework/Headers"
CFLAGS=( -x c -std=gnu11 -arch x86_64 -mkernel -nostdinc -fno-builtin -fno-common -fno-strict-aliasing
  -ffreestanding -mmacosx-version-min=15.0 -O2 -g0 -ferror-limit=0
  -I"$LKC/include" -I"$OUT/src" -I"$OUT/common" -I"$KHDR"
  -DKERNEL -DKERNEL_PRIVATE -D__KERNEL__ -DMODULE -DNVRM -DNV_VERSION_STRING=\"620.70.06\" -DNV_UVM_ENABLE
  -DNV_KERNEL_INTERFACE_LAYER -DNV_SPECTRE_V2=0 -DNVIDIA_UVM_ENABLED -DNVIDIA_UNDEF_LEGACY_BIT_MACROS -DLinux -D__linux__
  -include "$LKC/lkc_prelude.h"
  -Wall -Wno-unused-function -Wno-cast-qual -Wno-format-extra-args -Wno-unknown-pragmas )
if [ $# -eq 0 ]; then
  set -- $(sed -n 's|^NVIDIA_UVM_SOURCES += nvidia-uvm/||p' "$UVM/nvidia-uvm-sources.Kbuild")
fi
ok=0; bad=0; errs=0
for f in "$@"; do
  b=${f%.c}
  if xcrun clang "${CFLAGS[@]}" -c "$OUT/src/$f" -o "$OUT/obj/$b.o" > "$OUT/log/$b.txt" 2>&1; then
    ok=$((ok + 1)); printf 'ok    %s\n' "$f"
  else
    n=$(grep -c ' error: ' "$OUT/log/$b.txt"); bad=$((bad + 1)); errs=$((errs + n)); printf 'FAIL  %-40s %5d errors\n' "$f" "$n"
  fi
done
# lkc's own sources, with the same flags
for f in "$LKC"/*.c; do
  b=lkc_$(basename "$f" .c)
  if xcrun clang "${CFLAGS[@]}" -Wno-shadow -c "$f" -o "$OUT/obj/$b.o" > "$OUT/log/$b.txt" 2>&1; then
    ok=$((ok + 1)); printf 'ok    %s\n' "lkc/$(basename "$f")"
  else
    n=$(grep -c ' error: ' "$OUT/log/$b.txt"); bad=$((bad + 1)); errs=$((errs + n)); printf 'FAIL  %-40s %5d errors\n' "lkc/$(basename "$f")" "$n"
  fi
done
# NVGUVM's C side (nvidia-uvm's RM interface over NVRM's table), with the same flags and NVRM's table header
for f in "$BASE"/kexts/NVGUVM/*.c; do
  b=nvguvm_$(basename "$f" .c)
  if xcrun clang "${CFLAGS[@]}" -I"$BASE/kexts/NVRM" -I"$BASE/kexts/NVGUVM" -c "$f" -o "$OUT/obj/$b.o" > "$OUT/log/$b.txt" 2>&1; then
    ok=$((ok + 1)); printf 'ok    %s\n' "NVGUVM/$(basename "$f")"
  else
    n=$(grep -c ' error: ' "$OUT/log/$b.txt"); bad=$((bad + 1)); errs=$((errs + n)); printf 'FAIL  %-40s %5d errors\n' "NVGUVM/$(basename "$f")" "$n"
  fi
done
# lkc's IOKit side (C++, no lkc header)
for f in "$LKC"/*.cpp; do
  b=lkc_$(basename "$f" .cpp)
  if xcrun clang++ -arch x86_64 -fapple-kext -mkernel -nostdinc -std=c++17 -fno-rtti -fno-exceptions -fno-builtin \
       -fno-common -mmacosx-version-min=15.0 -O2 -g0 -I"$KHDR" -DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT \
       -Wall -c "$f" -o "$OUT/obj/$b.o" > "$OUT/log/$b.txt" 2>&1; then
    ok=$((ok + 1)); printf 'ok    %s\n' "lkc/$(basename "$f")"
  else
    n=$(grep -c ' error: ' "$OUT/log/$b.txt"); bad=$((bad + 1)); errs=$((errs + n)); printf 'FAIL  %-40s %5d errors\n' "lkc/$(basename "$f")" "$n"
  fi
done
echo "compiled $ok, failed $bad ($errs errors)"
[ "$bad" = 0 ]
