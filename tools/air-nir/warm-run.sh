#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# usage: tools/air-nir/warm-run.sh NVMTLDriver NVK.dylib OUTDIR
#
# Round 13: the function-constant warm-up serving a recorded set, on the road NVMTL_AIR_NIR picks (unset: AIR to NIR;
# 0: SPIR-V), through plugin-run.sh (its environment is passed on). Run 1 makes fc_kernel_a and fc_kernel_b (two
# constant sets of one kernel) and r_fcin and r_fcin_missing (two of a vertex and fragment pair) with every set recorded
# (the development plugin's test hook NVK_FAULT_INJECT=warm:0). Its caches are then copied without
# the entries a new driver or translator build sweeps (the road's nir1 and nrf1 entries; the SPIR-V road's fc1 entries),
# the records kept (.nirwarm.v1, .fcwarm.v1). Run 2 makes the first set of each first: the warm-up makes the second's
# entries in the background, and the second must then be served from them: on the road "air-nir warm-up: HIT" lines
# (the kernel's reflection, nrf1, and the render stages' NIR, nir1, rebuilt from their recorded keys), on the SPIR-V road
# "fc cache: HIT" lines of files the background wrote, at least two (on the road one of them a render stage's NIR); a
# warm-up that queued nothing fails. A recorded entry the caller reaches before a worker starts it is taken over by the
# caller (the warm-up's rule, counted as "taken over"): that depends on how soon the two workers start, and is allowed
# while the hits are there. Both runs' tests must pass. Exit 0 when it passes.
set -uo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
PLUGIN=${1:?usage: warm-run.sh NVMTLDriver NVK.dylib OUTDIR}; NVK=${2:?}; OUT=${3:?}
[ -e "$OUT" ] && { echo "warm-run.sh: $OUT exists" >&2; exit 2; }
mkdir -p "$OUT" || exit 2
road=1; [ "${NVMTL_AIR_NIR:-}" = 0 ] && road=0
NVK_FAULT_INJECT=warm:0 "$HERE/plugin-run.sh" "$PLUGIN" "$NVK" "$OUT/run1" fc_kernel_a fc_kernel_b r_fcin r_fcin_missing > "$OUT/run1.out" 2>&1 ||
  { echo "warm-run.sh: FAIL run 1"; tail -5 "$OUT/run1.out"; exit 1; }
mkdir -p "$OUT/cache2" && cp -R "$OUT/run1/aircache" "$OUT/cache2/aircache" || exit 2
[ -d "$OUT/run1/spvcache" ] && cp -R "$OUT/run1/spvcache" "$OUT/cache2/spvcache"
if [ "$road" = 1 ]; then rec=.nirwarm.v1; swept='\.(nir1|nrf1)\.'; else rec=.fcwarm.v1; swept='\.fc1\.'; fi
[ -s "$OUT/cache2/spvcache/$rec" ] || { echo "warm-run.sh: FAIL run 1 recorded nothing ($rec)"; exit 1; }
n=$(ls "$OUT/cache2/spvcache" | grep -E -c "$swept")
ls "$OUT/cache2/spvcache" | grep -E "$swept" | while read -r f; do rm "$OUT/cache2/spvcache/$f"; done
PLUGIN_RUN_CACHE=$OUT/cache2 "$HERE/plugin-run.sh" "$PLUGIN" "$NVK" "$OUT/run2" fc_kernel_a fc_kernel_b r_fcin r_fcin_missing > "$OUT/run2.out" 2>&1 ||
  { echo "warm-run.sh: FAIL run 2"; tail -5 "$OUT/run2.out"; exit 1; }
L=$OUT/run2/driver.log
if [ "$road" = 1 ]; then
  queued=$(grep -c 'air-nir warm-up: [0-9]* recorded entr' "$L"); hits=$(grep -c 'air-nir warm-up: HIT' "$L")
  [ "$(grep -c 'air-nir warm-up: HIT nir1' "$L")" -ge 1 ] || hits=0   # a render stage's NIR rebuilt from its key
else
  queued=$(grep -c 'fc warm-up: [0-9]* recorded variant' "$L"); hits=$(grep -c 'fc cache: HIT' "$L")
fi
took=$(grep -c 'TOOK OVER' "$L")
echo "warm-run.sh: road $road, $n swept entries, queued lines $queued, hits $hits, taken over $took"
[ "$queued" -ge 2 ] && [ "$hits" -ge 2 ] && { echo "warm-run.sh: PASS"; exit 0; }
echo "warm-run.sh: FAIL"; grep -E 'warm-up|fc cache' "$L" | head -10; exit 1
