#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# usage: tools/debug-layer/run.sh NVMTLDriver NVK.dylib OUTDIR
# debug_layer_test.m on both roads (unset NVMTL_AIR_NIR, then 0), with Metal's debug layer logging rather than
# asserting. NVMTLDriver: a development build of the plugin (build/build_plugin_dev.sh), put in a bundle folder of its own
# with links to the installed bundle's other files (its translator and AIR runtime, only read), as plugin-run.sh does;
# DL_INSTALLED: that bundle (default /Library/GPUBundles/NVMTLDriver.bundle). OUTDIR must not exist.
set -uo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
PLUGIN=${1:?usage: run.sh NVMTLDriver NVK.dylib OUTDIR}; NVK=${2:?}; OUT=${3:?}
[ -e "$OUT" ] && { echo "run.sh: $OUT exists" >&2; exit 2; }
INST=${DL_INSTALLED:-/Library/GPUBundles/NVMTLDriver.bundle}
[ -d "$INST/Contents/MacOS" ] || { echo "run.sh: no bundle at $INST" >&2; exit 2; }
mkdir -p "$OUT/nir" "$OUT/spv" || exit 2
B=$OUT/bundle/NVMTLDriver.bundle/Contents
mkdir -p "$B/MacOS" && cp "$PLUGIN" "$B/MacOS/NVMTLDriver" || exit 2
ln -s "$INST/Contents/Info.plist" "$B/Info.plist"; ln -s "$INST/Contents/Resources" "$B/Resources"
for f in "$INST"/Contents/MacOS/*; do n=$(basename "$f"); [ "$n" = NVMTLDriver ] || ln -s "$f" "$B/MacOS/$n"; done
PLUGIN=$B/MacOS/NVMTLDriver
xcrun -sdk macosx metal -c -o "$OUT/dl_types.air" "$HERE/dl_types.metal" && xcrun -sdk macosx metallib -o "$OUT/dl_types.metallib" "$OUT/dl_types.air" || exit 2
clang -fobjc-arc -O1 -Wall -framework Foundation -framework Metal -framework IOKit -o "$OUT/debug_layer_test" "$HERE/debug_layer_test.m" || exit 2
rc=0
for road in nir spv; do
  echo "== road $road"
  if [ $road = nir ]; then env -u NVMTL_AIR_NIR MTL_DEBUG_LAYER=1 MTL_DEBUG_LAYER_ERROR_MODE=nslog MTL_DEBUG_LAYER_WARNING_MODE=nslog \
      "$OUT/debug_layer_test" "$PLUGIN" "$NVK" "$OUT/dl_types.metallib" "$OUT/$road" || rc=1
  else NVMTL_AIR_NIR=0 MTL_DEBUG_LAYER=1 MTL_DEBUG_LAYER_ERROR_MODE=nslog MTL_DEBUG_LAYER_WARNING_MODE=nslog \
      "$OUT/debug_layer_test" "$PLUGIN" "$NVK" "$OUT/dl_types.metallib" "$OUT/$road" || rc=1
  fi
done
exit $rc
