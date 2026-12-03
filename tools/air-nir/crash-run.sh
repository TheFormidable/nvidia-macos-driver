#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# usage: tools/air-nir/crash-run.sh NVMTLDriver NVK.dylib OUTDIR
#
# Round 13, the safe start, through plugin-run.sh with the AIR-to-NIR road on (its environment is passed on):
#   kernel  run 1 makes fc_kernel_a with the development plugin's test hook NVK_FAULT_INJECT=compile:kernel fc_kernel,
#           which ends the process (SIGKILL) while it makes the kernel's pipeline on the road, its crash marker set; run 2,
#           with run 1's caches, must make fc_kernel_a on the SPIR-V road (and pass) and say so in its log, while
#           fc_gate_on, another kernel, still takes the road
#   render  the same for the render pipeline of r_fcin (compile:pipeline rfi_vs+rfi_fs); r_fcin_missing, the same
#           functions with other constants, still takes the road
#   boot    NVK_FAULT_INJECT=nvairnir:0, which reads as the accelerator publishing boot argument nvairnir=0: fc_kernel_a
#           and r_fcin pass on the SPIR-V road and the log names the boot argument
# Exit 0 when every scene passes.
set -uo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
PLUGIN=${1:?usage: crash-run.sh NVMTLDriver NVK.dylib OUTDIR}; NVK=${2:?}; OUT=${3:?}
[ -e "$OUT" ] && { echo "crash-run.sh: $OUT exists" >&2; exit 2; }
mkdir -p "$OUT" || exit 2
fails=0
road_of() { grep -E "^$1 +PASS +road $2" "$3" > /dev/null; }
scene() {   # name hook crashed-test other-test
  local n=$1 hook=$2 t=$3 o=$4
  NVMTL_AIR_NIR=1 NVK_FAULT_INJECT="$hook" "$HERE/plugin-run.sh" "$PLUGIN" "$NVK" "$OUT/$n-1" "$t" > "$OUT/$n-1.out" 2>&1; local rc=$?
  local marks; marks=$(ls "$OUT/$n-1/spvcache/.airnir-compile" 2>/dev/null | wc -l | tr -d ' ')
  if [ "$rc" = 0 ] || [ "$marks" = 0 ]; then echo "crash-run.sh: $n FAIL run 1 (rc $rc, $marks marker(s) left)"; fails=$((fails+1)); return; fi
  NVMTL_AIR_NIR=1 PLUGIN_RUN_CACHE=$OUT/$n-1 "$HERE/plugin-run.sh" "$PLUGIN" "$NVK" "$OUT/$n-2" "$t" "$o" > "$OUT/$n-2.out" 2>&1
  if road_of "$t" spirv "$OUT/$n-2.out" && road_of "$o" nir "$OUT/$n-2.out" &&
     grep -q 'a process died while it made' "$OUT/$n-2/driver.log"; then
    echo "crash-run.sh: $n PASS (run 1 killed with $marks marker(s) left; run 2: $t on the SPIR-V road, $o on the road)"
  else
    echo "crash-run.sh: $n FAIL run 2"; grep -E "^($t|$o) " "$OUT/$n-2.out"; grep 'a process died' "$OUT/$n-2/driver.log" | head -2; fails=$((fails+1))
  fi
}
scene kernel "compile:kernel fc_kernel" fc_kernel_a fc_gate_on
scene render "compile:pipeline rfi_vs+rfi_fs" r_fcin r_fcin_missing
NVMTL_AIR_NIR=1 NVK_FAULT_INJECT=nvairnir:0 "$HERE/plugin-run.sh" "$PLUGIN" "$NVK" "$OUT/boot" fc_kernel_a r_fcin > "$OUT/boot.out" 2>&1
if road_of fc_kernel_a spirv "$OUT/boot.out" && road_of r_fcin spirv "$OUT/boot.out" && grep -q 'boot argument nvairnir=0' "$OUT/boot/driver.log"; then
  echo "crash-run.sh: boot PASS (fc_kernel_a and r_fcin on the SPIR-V road, nvairnir=0 named)"
else
  echo "crash-run.sh: boot FAIL"; grep -E "^(fc_kernel_a|r_fcin) " "$OUT/boot.out"; fails=$((fails+1))
fi
[ "$fails" = 0 ] && { echo "crash-run.sh: PASS"; exit 0; }
echo "crash-run.sh: FAIL ($fails scene(s))"; exit 1
