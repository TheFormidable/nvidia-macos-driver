#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# usage: tools/fetch-direct/run.sh NVMTLDriver NVK.dylib OUTDIR
# fetch_direct_test.m on both roads (NVMTL_AIR_NIR unset, then 0), as a normal user process, in three modes:
#   direct   NVMTL_NO_FBFETCH=1 (framebuffer fetch off, as in WindowServer): every case as the model
#   zeros    the same with NVMTL_FETCH_DIRECT=0 (the escape, 3.0.48): every case that reads must fail against the model
#            and match the zeros model (FD_EXPECT=zeros)
#   on       fetch on (input attachments, every other process's default): every case as the model, for comparison
# FD_COST=1 adds the cost of a pass of 200 reading draws in the direct, copies (NVMTL_FETCH_COPY=1) and zeros modes.
# NVMTLDriver: a development build of the plugin (build/build_plugin_dev.sh), put in a bundle folder of its own with links
# to the installed bundle's other files (its translator and AIR runtime, only read), as plugin-run.sh does;
# FD_INSTALLED: that bundle (default /Library/GPUBundles/NVMTLDriver.bundle). NVRM's fault counters are read before and
# after every run; the script stops if one rises. OUTDIR must not exist.
set -uo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
PLUGIN=${1:?usage: run.sh NVMTLDriver NVK.dylib OUTDIR}; NVK=${2:?}; OUT=${3:?}
[ -e "$OUT" ] && { echo "run.sh: $OUT exists" >&2; exit 2; }
INST=${FD_INSTALLED:-/Library/GPUBundles/NVMTLDriver.bundle}
[ -d "$INST/Contents/MacOS" ] || { echo "run.sh: no bundle at $INST" >&2; exit 2; }
B=$OUT/bundle/NVMTLDriver.bundle/Contents
mkdir -p "$B/MacOS" && cp "$PLUGIN" "$B/MacOS/NVMTLDriver" || exit 2
ln -s "$INST/Contents/Info.plist" "$B/Info.plist"; ln -s "$INST/Contents/Resources" "$B/Resources"
for f in "$INST"/Contents/MacOS/*; do n=$(basename "$f"); [ "$n" = NVMTLDriver ] || ln -s "$f" "$B/MacOS/$n"; done
PLUGIN=$B/MacOS/NVMTLDriver
xcrun -sdk macosx metal -c -o "$OUT/fd.air" "$HERE/fd.metal" && xcrun -sdk macosx metallib -o "$OUT/fd.metallib" "$OUT/fd.air" || exit 2
clang -fobjc-arc -O1 -Wall -framework Foundation -framework Metal -framework IOKit -o "$OUT/fetch_direct_test" "$HERE/fetch_direct_test.m" || exit 2
counters() { for n in debug.nvrm_xid_count debug.nvrm_chan_recovered debug.nvrm_chan_gave_up debug.nvrm_chan_dropped; do printf '%s ' "$(sysctl -n $n)"; done; }
c0=$(counters); rc=0
one() {   # name env...
  local name=$1; shift
  mkdir -p "$OUT/$name"
  env "$@" MESA_SHADER_CACHE_DISABLE=true "$OUT/fetch_direct_test" "$PLUGIN" "$NVK" "$OUT/fd.metallib" "$OUT/$name" > "$OUT/$name.txt" 2>&1 || rc=1
  echo "$name: $(tail -1 "$OUT/$name.txt")"; grep -h '^cost' "$OUT/$name.txt"
  [ "$(counters)" = "$c0" ] || { echo "a fault counter rose ($c0-> $(counters)): stopping"; exit 3; }
}
for road in nir spv; do
  if [ $road = nir ]; then R=(-u NVMTL_AIR_NIR); else R=(NVMTL_AIR_NIR=0); fi
  one direct-$road "${R[@]}" NVMTL_NO_FBFETCH=1 ${FD_COST:+FD_COST=1}
  one zeros-$road "${R[@]}" NVMTL_NO_FBFETCH=1 NVMTL_FETCH_DIRECT=0 FD_EXPECT=zeros ${FD_COST:+FD_COST=1}
  one on-$road -u NVMTL_NO_FBFETCH "${R[@]}"
  [ -n "${FD_COST:-}" ] && one copies-$road "${R[@]}" NVMTL_NO_FBFETCH=1 NVMTL_FETCH_COPY=1 FD_COST=1 FD_CASES=none
done
echo "result: $([ $rc = 0 ] && echo PASS || echo FAIL)"
exit $rc
