#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# kept-port-stress/run.sh OUTDIR NVK.dylib TRANSLATOR.dylib AIRSWEEP (round 16): writes gen.py's fragments into OUTDIR/src,
# compiles each (Apple's metal -c, the installed bundle's AIR disassembler) and runs airsweep over them with the kept
# buffers compared: OUTDIR/result.txt has a KSELF line for each function the road decides (SAME or DIFFERENT against the
# translator's lowered module) and a DSC line for each that asks. Nothing runs on the GPU.
set -uo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); OUT=${1:?outdir}; NVK=${2:?nvk}; X=${3:?translator}; SW=${4:?airsweep}
mkdir -p "$OUT/air" "$OUT/ll" && cd "$OUT" || exit 2
python3 -I "$HERE/gen.py" > /dev/null || exit 2
D=/Library/GPUBundles/NVMTLDriver.bundle/Contents/MacOS/nvmtl-air-dis
: > list.txt
for f in src/*.metal; do n=$(basename "$f" .metal)
  xcrun -sdk macosx metal -c -o "air/$n.air" "$f" 2> "air/$n.err" || { echo "does not compile: $n"; continue; }
  "$D" -S "air/$n.air" -o "ll/$n.ll" && echo "$PWD/ll/$n.ll" >> list.txt
done
MESA_SHADER_CACHE_DISABLE=true NVMTL_AIR_NIR_DEBUG=1 AIRSWEEP_KEPT_ALL=1 "$SW" --reflect "$NVK" \
  /Library/GPUBundles/NVMTLDriver.bundle/Contents/MacOS/air-runtime/libLLVM.dylib "$X" list.txt 2>&1 |
  grep -E '^KSELF|^DSC|kept buffers:' > result.txt
echo "decided $(grep -c '^KSELF' result.txt), different $(grep '^KSELF' result.txt | grep -vc 'SAME$'), asking $(grep -c '^DSC' result.txt)"
