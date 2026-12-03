#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# usage: tools/air-nir/spirv-log-run.sh NVMTLDriver NVK.dylib OUTDIR [TEST...]
#
# Round 14: every pipeline or function that goes to the SPIR-V road while the road is on says so in the system log, at
# the default level and in release builds too ("SPIR-V road in <process>: <stage> <function>: <why>"), once per function
# per process. Runs TESTS (default r_primid and tex_cube_rd, which the road refuses and the SPIR-V road makes) three
# times each in one process (PLUGIN_RUN_TIMES=3) on the road, through plugin-run.sh (its environment is passed on), and
# reads the system log of that window: each refused test's function must have exactly one such line, at the default
# level, with a reason. Exit 0 when it passes.
set -uo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
PLUGIN=${1:?usage: spirv-log-run.sh NVMTLDriver NVK.dylib OUTDIR [TEST...]}; NVK=${2:?}; OUT=${3:?}; shift 3
TESTS=("$@"); [ ${#TESTS[@]} -gt 0 ] || TESTS=(r_primid tex_cube_rd)
[ -e "$OUT" ] && { echo "spirv-log-run.sh: $OUT exists" >&2; exit 2; }
mkdir -p "$OUT" || exit 2
t0=$(date '+%Y-%m-%d %H:%M:%S')
NVMTL_AIR_NIR=1 PLUGIN_RUN_TIMES=3 "$HERE/plugin-run.sh" "$PLUGIN" "$NVK" "$OUT/run" "${TESTS[@]}" > "$OUT/run.out" 2>&1
rc=$?
sleep 2
/usr/bin/log show --start "$t0" --style compact --predicate 'process == "plugin_run" AND eventMessage CONTAINS "SPIR-V road in plugin_run: "' 2>/dev/null |
  grep -v '^Timestamp' > "$OUT/log.txt"
echo "spirv-log-run.sh: run rc $rc; $(wc -l < "$OUT/log.txt" | tr -d ' ') SPIR-V road line(s)"
cut -c1-220 "$OUT/log.txt"
bad=0
# the functions the refused tests made: every SPIR-V road line names one, at the default level (compact style "Df"), once
n=$(grep -c . "$OUT/log.txt"); [ "$n" -ge 1 ] || bad=1
dup=$(sed -E 's/.*SPIR-V road in plugin_run: [a-z ]+ ([^:]+):.*/\1/' "$OUT/log.txt" | sort | uniq -d | head -1)
[ -z "$dup" ] || { echo "spirv-log-run.sh: $dup logged more than once"; bad=1; }
grep -v -E '^[0-9-]+ [0-9:.]+ Df ' "$OUT/log.txt" | grep -q . && { echo "spirv-log-run.sh: a line not at the default level"; bad=1; }
grep -E 'SPIR-V road in plugin_run: [a-z ]+ [^:]+: *$' "$OUT/log.txt" | grep -q . && { echo "spirv-log-run.sh: a line without a reason"; bad=1; }
for t in "${TESTS[@]}"; do
  grep -E "^$t " "$OUT/run.out" | grep -q -E 'PASS|SKIPPED' || { echo "spirv-log-run.sh: $t did not pass"; bad=1; }
done
want=${SPIRV_LOG_WANT:-2}
[ "$n" -ge "$want" ] || { echo "spirv-log-run.sh: $n line(s), want at least $want (one per refused test)"; bad=1; }
[ "$rc" = 0 ] && [ "$bad" = 0 ] && { echo "spirv-log-run.sh: PASS"; exit 0; }
echo "spirv-log-run.sh: FAIL"; exit 1
