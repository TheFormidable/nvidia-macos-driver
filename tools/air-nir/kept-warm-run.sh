#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# usage: tools/air-nir/kept-warm-run.sh NVMTLDriver NVK.dylib OUTDIR
#
# Round 14: a function with a kept buffer (r_fckept: a fragment function made with function constants that indexes a
# buffer with a value read from memory) and recorded constant sets makes no SPIR-V when its process starts, nor in the
# background, through plugin-run.sh (its environment is passed on). Run 1, on the SPIR-V road (NVMTL_AIR_NIR=0), makes
# both sets (r_fckept_a, r_fckept_b) with every SPIR-V variant recorded (.fcwarm.v1, the development plugin's test hook
# NVK_FAULT_INJECT=warm:0), as the desktop's caches hold records from before the road. Its caches are then copied without
# their fc1 entries (as a new driver or translator build sweeps them), the records kept. Run 2, on the road
# (NVMTL_AIR_NIR=1), makes r_fckept_a: it must take the road, its fragment function must be made without the translator
# (newFunctionWithName:constantValues: makes no SPIR-V), no recorded SPIR-V variant may be queued in the background
# ("fc warm-up: N recorded variant(s)"), and no fc1 entry may be written but the one of its own set that the kept-buffer
# retry reads (the translator's module of r_fckept_a, which says which buffers it keeps: at most 1 entry, 0 once the road
# decides them itself). On 3.0.32 the function's reflection was refused for want of the kept buffers,
# newFunctionWithName:constantValues: translated it at once and queued every recorded SPIR-V set (2 fc1 entries made).
# Exit 0 when it passes.
set -uo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
PLUGIN=${1:?usage: kept-warm-run.sh NVMTLDriver NVK.dylib OUTDIR}; NVK=${2:?}; OUT=${3:?}
[ -e "$OUT" ] && { echo "kept-warm-run.sh: $OUT exists" >&2; exit 2; }
mkdir -p "$OUT" || exit 2
NVMTL_AIR_NIR=0 NVK_FAULT_INJECT=warm:0 "$HERE/plugin-run.sh" "$PLUGIN" "$NVK" "$OUT/run1" r_fckept_a r_fckept_b > "$OUT/run1.out" 2>&1 ||
  { echo "kept-warm-run.sh: FAIL run 1"; tail -5 "$OUT/run1.out"; exit 1; }
mkdir -p "$OUT/cache2" && cp -R "$OUT/run1/aircache" "$OUT/cache2/aircache" && cp -R "$OUT/run1/spvcache" "$OUT/cache2/spvcache" || exit 2
[ "$(grep -c fck_fs "$OUT/cache2/spvcache/.fcwarm.v1" 2>/dev/null || true)" != 0 ] || [ -s "$OUT/cache2/spvcache/.fcwarm.v1" ] ||
  { echo "kept-warm-run.sh: FAIL run 1 recorded no SPIR-V set (.fcwarm.v1)"; exit 1; }
recs=$(wc -l < "$OUT/cache2/spvcache/.fcwarm.v1" | tr -d ' ')
ls "$OUT/cache2/spvcache" | grep -E '\.fc1\.' | while read -r f; do rm "$OUT/cache2/spvcache/$f"; done
NVMTL_AIR_NIR=1 PLUGIN_RUN_CACHE=$OUT/cache2 "$HERE/plugin-run.sh" "$PLUGIN" "$NVK" "$OUT/run2" r_fckept_a > "$OUT/run2.out" 2>&1
rc=$?
L=$OUT/run2/driver.log
queued=$(grep -c 'fc warm-up: [0-9]* recorded variant' "$L"); made=$(ls "$OUT/cache2/spvcache" | grep -E -c '\.fc1\.')
eager=$(grep -c 'fragment fck_fs is made with the translator' "$L"); spv=$(grep -c 'fck_fs translated to SPIR-V now' "$L")
road=$(grep -E '^r_fckept_a ' "$OUT/run2.out" | grep -c ' road nir ')
echo "kept-warm-run.sh: $recs SPIR-V record(s); run 2 rc $rc, on the road $road, made with the translator $eager, queued lines $queued, fc1 entries made $made, SPIR-V made for the retry $spv"
grep -E '^r_fckept' "$OUT/run2.out" | cut -c1-160
[ "$rc" = 0 ] && [ "$road" = 1 ] && [ "$eager" = 0 ] && [ "$queued" = 0 ] && [ "$made" -le 1 ] && [ "$made" -le "$spv" ] && { echo "kept-warm-run.sh: PASS"; exit 0; }
echo "kept-warm-run.sh: FAIL"; grep -E 'fc warm-up|fck_fs' "$L" | head -10; exit 1
