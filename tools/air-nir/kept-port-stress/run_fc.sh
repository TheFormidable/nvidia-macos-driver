#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# kept-port-stress/run_fc.sh OUTDIR NVK.dylib TRANSLATOR.dylib AIRSWEEP (round 18): gen_fc.py's function-constant
# fragments (GEN=gen_call.py: gen_call.py's buffers passed to helpers) compiled (Apple's metal -c, the installed bundle's
# AIR disassembler) and swept with their list's constant sets, the frontend's debug and the translator's planner
# (METAL2VULKAN_RETRY_DEBUG=1) kept: OUTDIR/result.txt has KSELF (decided, SAME or DIFFERENT), DSC, "kept buffers:",
# the folding view's "k18 blocks" and the planner's lines (tools/air-nir/kept_port_blocks.py compares the blocks).
# Nothing runs on the GPU.
set -uo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); OUT=${1:?outdir}; NVK=${2:?nvk}; X=${3:?translator}; SW=${4:?airsweep}
mkdir -p "$OUT/air" "$OUT/ll" && cd "$OUT" || exit 2
python3 -I "$HERE/${GEN:-gen_fc.py}" > /dev/null || exit 2
D=/Library/GPUBundles/NVMTLDriver.bundle/Contents/MacOS/nvmtl-air-dis
for f in src/*.metal; do n=$(basename "$f" .metal)
  xcrun -sdk macosx metal -c -o "air/$n.air" "$f" 2> "air/$n.err" || { echo "does not compile: $n"; continue; }
  "$D" -S "air/$n.air" -o "ll/$n.ll" || echo "does not disassemble: $n"
done
sed "s#@LL@#$PWD/ll#" list.txt > list-abs.txt
MESA_SHADER_CACHE_DISABLE=true NVMTL_AIR_NIR_DEBUG=1 METAL2VULKAN_RETRY_DEBUG=1 AIRSWEEP_KEPT_ALL=1 "$SW" --reflect "$NVK" \
  /Library/GPUBundles/NVMTLDriver.bundle/Contents/MacOS/air-runtime/libLLVM.dylib "$X" list-abs.txt 2>&1 |
  grep -E '^KSELF|^DSC|^RFL|kept buffers:|function-constant folding|k18 blocks|planner: function=' | cut -c1-600 > result.txt
echo "decided $(grep -c '^KSELF' result.txt), different $(grep '^KSELF' result.txt | grep -vc 'SAME$'), asking $(grep -c '^DSC' result.txt)"
