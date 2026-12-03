#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# usage: tools/metal-events/run_shared_event_test.sh NVMTLDriver NVK.dylib OUTDIR
# shared_event_test.m (shared events between two processes) on a development build of the plugin
# (build/build_plugin_dev.sh) over NVK, as a normal user process:
#   on-nir, on-spv   the default (handles between processes on) with NVMTL_AIR_NIR unset and =0: PASS expected
#   off              NVMTL_SHARED_EVENT_HANDLES=0, the escape: both handles nil, as in 3.0.48
#   nowake           the negative control: the same plugin source built without the line that asks the shared event
#                    to pump this process's command buffers (NVMTLEventSync.m, nvmtlWakeWhen:); the child's command
#                    buffer that waits on the parent's signal must then never complete (the child exits 14). It shows
#                    that the wake, not something else, releases a wait on another process's signal.
# Set SEV_NOWAKE=0 to skip the negative control (it builds the plugin once more, about a minute, in OUTDIR); it needs
# NM_VULKAN_INCLUDE (the Vulkan headers build/build_plugin_dev.sh compiles with). NVRM's four fault counters
# are read before and after every run; the script stops if one rises. OUTDIR must not exist.
set -uo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); TREE=$(cd "$HERE/../.." && pwd)
PLUGIN=${1:?usage: run_shared_event_test.sh NVMTLDriver NVK.dylib OUTDIR}; NVK=${2:?}; OUT=${3:?}
[ -e "$OUT" ] && { echo "run_shared_event_test.sh: $OUT exists" >&2; exit 2; }
mkdir -p "$OUT" || exit 2
counters() { for n in debug.nvrm_xid_count debug.nvrm_chan_recovered debug.nvrm_chan_gave_up debug.nvrm_chan_dropped; do printf '%s ' "$(sysctl -n $n)"; done; }
c0=$(counters)
clang -fobjc-arc -O1 -Wall -framework Foundation -framework Metal -framework IOKit -framework IOSurface \
  -o "$OUT/shared_event_test" "$HERE/shared_event_test.m" || exit 2
rc=0
run() {   # name expected-exit env...
  local name=$1 want=$2; shift 2
  mkdir -p "$OUT/$name"
  env "$@" MESA_SHADER_CACHE_DISABLE=true "$OUT/shared_event_test" "$P" "$NVK" "$OUT/$name" > "$OUT/$name.txt" 2>&1
  local got=$? c; c=$(counters)
  local verdict=ok; [ "$got" = "$want" ] || { verdict=WRONG; rc=1; }
  echo "$name: exit $got (expected $want) $verdict; counters $c"
  [ "$c" = "$c0" ] || { echo "a fault counter rose ($c0-> $c): stopping"; exit 3; }
}
P=$PLUGIN
run on-nir 0 -u NVMTL_SHARED_EVENT_HANDLES -u NVMTL_AIR_NIR
run on-spv 0 -u NVMTL_SHARED_EVENT_HANDLES NVMTL_AIR_NIR=0
run off 0 NVMTL_SHARED_EVENT_HANDLES=0
if [ "${SEV_NOWAKE:-1}" != 0 ]; then
  W=$OUT/nowake-tree; mkdir -p "$W/build"
  cp -cR "$TREE/plugin" "$W/plugin" && cp "$TREE/build/build_plugin_dev.sh" "$TREE/build/warn_ceiling.sh" "$W/build/" || exit 2
  # take out the wake: the respondsToSelector:@selector(nvmtlWakeWhen:) test and the call it guards
  n=$(grep -c 'nvmtlWakeWhen:' "$W/plugin/NVMTLEventSync.m")
  python3 -c 'import sys; p=sys.argv[1]; L=open(p).read().split("\n"); i=[k for k,l in enumerate(L) if "respondsToSelector:@selector(nvmtlWakeWhen:)" in l]; [L.__delitem__(k) for k in (i[0]+1, i[0])] if len(i)==1 else None; open(p,"w").write("\n".join(L))' "$W/plugin/NVMTLEventSync.m"
  [ "$n" -ge 1 ] && ! grep -q 'nvmtlWakeWhen:' "$W/plugin/NVMTLEventSync.m" || { echo "nowake: the wake line was not found/removed"; exit 2; }
  ( cd "$W" && NULLMOTH_BUILD_ROOT=$W NM_VULKAN_INCLUDE=${NM_VULKAN_INCLUDE:?set NM_VULKAN_INCLUDE for the nowake build} bash build/build_plugin_dev.sh "$OUT/nowake-plugin" ) > "$OUT/nowake-build.txt" 2>&1 \
    || { echo "nowake: build failed (see nowake-build.txt)"; exit 2; }
  P=$OUT/nowake-plugin/NVMTLDriver
  run nowake 1 -u NVMTL_SHARED_EVENT_HANDLES
  grep -q 'child exit 14' "$OUT/nowake.txt" || { echo "nowake: the child did not report a command buffer that never completed (exit 14)"; rc=1; }
fi
echo "result: $([ $rc = 0 ] && echo PASS || echo FAIL)"
exit $rc
