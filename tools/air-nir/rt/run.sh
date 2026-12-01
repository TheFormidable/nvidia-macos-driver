#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# usage: tools/air-nir/rt/run.sh NVMTLDriver NVK.dylib OUTDIR make METALLIB ENTRY...
#        tools/air-nir/rt/run.sh NVMTLDriver NVK.dylib OUTDIR card
#
# Round 24: rt_test.m through the plugin, without installing it, in a bundle folder made as plugin-run.sh makes one
# (OUTDIR/bundle: the plugin copied, links to the installed bundle's Info.plist, Resources, air-runtime, translator and
# AIR decoder, read only; RT_INSTALLED or PLUGIN_RUN_INSTALLED names that bundle, default the installed one). "card"
# compiles rt_card.metal with Apple's Metal compiler into OUTDIR ("tgcard": tg_card.metal). NVMTL_AIR_NIR picks the road; NVK_HWRT_QUERY must be
# unset (NVK's software traversal only). OUTDIR must not exist. Exit as rt_test's (3: a fault counter rose).
set -uo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
PLUGIN=${1:?usage: run.sh NVMTLDriver NVK.dylib OUTDIR make|card ...}; NVK=${2:?}; OUT=${3:?}; shift 3
INST=${RT_INSTALLED:-${PLUGIN_RUN_INSTALLED:-/Library/GPUBundles/NVMTLDriver.bundle}}
[ -e "$OUT" ] && { echo "run.sh: $OUT exists; each run needs a new folder" >&2; exit 2; }
[ -n "${NVK_HWRT_QUERY:-}" ] && { echo "run.sh: NVK_HWRT_QUERY is set; this test runs NVK's software traversal only" >&2; exit 2; }
[ -d "$INST/Contents/MacOS/air-runtime" ] || { echo "run.sh: no air-runtime in $INST" >&2; exit 2; }
B=$OUT/bundle/NVMTLDriver.bundle/Contents
mkdir -p "$B/MacOS" || exit 2
cp "$PLUGIN" "$B/MacOS/NVMTLDriver" || exit 2
ln -s "$INST/Contents/Info.plist" "$B/Info.plist"
ln -s "$INST/Contents/Resources" "$B/Resources"
for f in "$INST"/Contents/MacOS/*; do
  n=$(basename "$f"); [ "$n" = NVMTLDriver ] || ln -s "$f" "$B/MacOS/$n"
done
clang -O1 -fno-objc-arc -Wall -Wextra -Wno-unused-parameter -framework Foundation -framework Metal -framework IOKit \
  -o "$OUT/rt_test" "$HERE/rt_test.m" || { echo "run.sh: rt_test does not build" >&2; exit 2; }
if [ "${1:-}" = card ]; then
  xcrun -sdk macosx metal -c -o "$OUT/rt_card.air" "$HERE/rt_card.metal" &&
    xcrun -sdk macosx metallib -o "$OUT/rt_card.metallib" "$OUT/rt_card.air" || { echo "run.sh: rt_card.metal does not compile" >&2; exit 2; }
  set -- card "$OUT/rt_card.metallib"
elif [ "${1:-}" = tgcard ]; then
  xcrun -sdk macosx metal -c -o "$OUT/tg_card.air" "$HERE/tg_card.metal" &&
    xcrun -sdk macosx metallib -o "$OUT/tg_card.metallib" "$OUT/tg_card.air" || { echo "run.sh: tg_card.metal does not compile" >&2; exit 2; }
  set -- tgcard "$OUT/tg_card.metallib"
fi
"$OUT/rt_test" "$B/MacOS/NVMTLDriver" "$NVK" "$OUT" "$@"
