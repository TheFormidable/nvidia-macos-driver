#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# usage: tools/air-nir/no-oracle/run.sh NVK.dylib TRANSLATOR.dylib|- LIST OUTDIR [no-oracle|validate|production]
#
# The validation without an oracle (round 26, docs/AIR-TO-NIR.md): builds nocheck (nocheck.c) into OUTDIR, runs it over
# LIST ("path<TAB>entry[<TAB>index=hex,...]" lines; path the AIR text as the plugin's cache keeps it, or an .air file)
# with the mode given (no-oracle, the default: the experimental mode, NVMTL_AIR_NIR_NO_ORACLE; validate: the production
# rules, checked, for the calibration on functions that have an oracle), then no_oracle.py: the checks a to e of every
# function, OUTDIR/report.txt and OUTDIR/report.tsv. Pipelines are created and their machine code read; nothing is
# dispatched. The four fault counters are read before and after (tools/card_selftest.py's), and the run stops with 3 if
# one rose. OUTDIR must not exist yet. PLUGIN_RUN_VULKAN_INCLUDE: the Vulkan headers (default: the Mesa tree next to
# NVK.dylib); NOCHECK_LLVM: the LLVM library (default: the installed bundle's air-runtime).
set -uo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$HERE/../../.." && pwd)
NVK=${1:?usage: run.sh NVK.dylib TRANSLATOR.dylib\|- LIST OUTDIR [mode]}; X=${2:?}; LIST=${3:?}; OUT=${4:?}; MODE=${5:-no-oracle}
[ -e "$OUT" ] && { echo "run.sh: $OUT exists; each run needs a new folder" >&2; exit 2; }
VKINC=${PLUGIN_RUN_VULKAN_INCLUDE:-$(cd "$(dirname "$NVK")" && pwd)/mesa/include}
LLVM=${NOCHECK_LLVM:-/Library/GPUBundles/NVMTLDriver.bundle/Contents/MacOS/air-runtime/libLLVM.dylib}
mkdir -p "$OUT" || exit 2
xcrun clang -arch x86_64 -O1 -Wall -Wno-missing-field-initializers -I "$ROOT/nvk/air" -I "$ROOT/plugin" -I "$VKINC" \
  -o "$OUT/nocheck" "$HERE/nocheck.c" || { echo "run.sh: nocheck does not build" >&2; exit 2; }
counters() { for n in debug.nvrm_xid_count debug.nvrm_chan_recovered debug.nvrm_chan_gave_up debug.nvrm_chan_dropped; do
  printf '%s=%s ' "${n#debug.}" "$(sysctl -n $n 2>/dev/null)"; done; }
c0=$(counters); echo "counters before: $c0"
NOCHECK_MODE=$MODE MESA_SHADER_CACHE_DISABLE=true "$OUT/nocheck" "$NVK" "$LLVM" "$X" "$LIST" "$OUT" > "$OUT/nocheck.txt" 2> "$OUT/nocheck.err"
rc=$?; c1=$(counters); echo "nocheck exit $rc; counters after: $c1"
[ "$c0" = "$c1" ] || { echo "run.sh: a fault counter rose: stop all GPU work and find why offline" >&2; exit 3; }
python3 "$HERE/no_oracle.py" "$OUT" --tsv "$OUT/report.tsv" > "$OUT/report.txt" 2>&1
tail -8 "$OUT/report.txt"
