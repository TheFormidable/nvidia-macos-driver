#!/bin/bash
# usage: tools/vk-interlock/run_probe.sh NVK.dylib [PROBE_NVK.dylib]
#
# Runs interlock_probe.c (the fragment-ordering test: N triangles in one draw, each fragment a read-modify-write of one
# texel) on the card, as an ordinary user process, each run a process of its own with a 30 s limit.
#
# NVK.dylib: a build of this tree (opened directly, not the installed one). With it alone only stage 0 runs: the
# "none" runs, which show what the card does without ordering.
#
# PROBE_NVK.dylib: a build of the same Mesa tree (after build/build_nvk.sh's patch chain) with interlock-probe.patch of
# this folder applied on top (patch -p1). That patch is no part of the driver: no build script applies it and its build
# is never packaged or installed, because it offers VK_EXT_fragment_shader_interlock without implementing it. It takes
# NVK_PROBE_INTERLOCK_CTRL, NVK_PROBE_TICKET and NAK_PROBE_INTERLOCK from the environment (its comments say what each
# does). With it stages 1 to 4 run, from the least to the most that is asked of the card:
#   1  begin/end compiled to nothing, no method sent: must give what stage 0 gave
#   2  SET_PIXEL_SHADER_INTERLOCK_CONTROL (0x1224 of the 3D class, clb197.h on) alone, four values
#   3  the shader header's READS_INTERLOCK_TICKET alone, without and with the method
#   4  the ordering ticket read at begin (S2R 0x0f), without and with the method; the tickets are printed
#   5  (plan-2) the tickets fragment by fragment by quad, partial coverage, the 16-bit wrap, 4x MSAA, the dispenser, and
#      plan-1's wait with its words in device-local and host-visible memory
# The script stops at the first run that ends in a GPU fault or a timeout (exit 3 of the program, or the 30 s limit) and
# says which. Its output is the result: nothing here passes or fails.
#
# Environment: PROBE_VULKAN_INCLUDE the Vulkan headers (default: the Mesa tree next to NVK.dylib in build_nvk.sh's out
# dir); PROBE_WORK the folder for the binary (default: a temporary folder); PROBE_STAGES (default "0 1 2 3 4 5").
set -u
NVK=${1:?usage: run_probe.sh NVK.dylib [PROBE_NVK.dylib]}
PROBE=${2:-}
HERE=$(cd "$(dirname "$0")" && pwd)
VKINC=${PROBE_VULKAN_INCLUDE:-$(cd "$(dirname "$NVK")" && pwd)/mesa/include}
[ -f "$VKINC/vulkan/vulkan_core.h" ] || { echo "run_probe.sh: no Vulkan headers in $VKINC (set PROBE_VULKAN_INCLUDE)" >&2; exit 2; }
W=${PROBE_WORK:-$(mktemp -d)}
mkdir -p "$W"
cc -O1 -g -I"$VKINC" -o "$W/interlock_probe" "$HERE/interlock_probe.c" || { echo "run_probe.sh: interlock_probe does not build" >&2; exit 2; }
STAGES=${PROBE_STAGES:-0 1 2 3 4 5}

# one run: a label, the library, the environment (as VAR=value words), the program's run names
one() {
  local label=$1 lib=$2 envs=$3; shift 3
  echo "=== $label   [$envs] $*"
  # perl's alarm is the limit: macOS has no timeout(1)
  env MESA_SHADER_CACHE_DISABLE=true $envs perl -e 'alarm 30; exec @ARGV' "$W/interlock_probe" "$lib" "$@"
  local rc=$?
  if [ $rc -ne 0 ]; then
    echo "=== STOP: \"$label\" ended with $rc (3 a GPU fault or a fence timeout, 142 the 30 s limit) - nothing more is run"
    exit 3
  fi
}
has() { case " $STAGES " in *" $1 "*) return 0;; esac; return 1; }

if has 0; then
  one "stage 0: no ordering asked" "$NVK" "" none-sum none-hash none-disjoint none-tickets
fi
[ -n "$PROBE" ] || { echo "=== no probe build named: stages 1 to 4 are not run"; exit 0; }
if has 1; then
  one "stage 1: begin/end compiled to nothing" "$PROBE" "NVK_PROBE_INTERLOCK=1" lock-sum lock-hash lock-disjoint
fi
if has 2; then
  for ctrl in 2 6 1 10; do
    one "stage 2: the control method alone, value $ctrl" "$PROBE" "NVK_PROBE_INTERLOCK=1 NVK_PROBE_INTERLOCK_CTRL=$ctrl" lock-sum lock-hash lock-disjoint
  done
fi
if has 3; then
  one "stage 3: READS_INTERLOCK_TICKET alone" "$PROBE" "NVK_PROBE_INTERLOCK=1 NAK_PROBE_INTERLOCK=4" lock-sum lock-hash lock-disjoint
  one "stage 3: READS_INTERLOCK_TICKET and the control method (2)" "$PROBE" "NVK_PROBE_INTERLOCK=1 NAK_PROBE_INTERLOCK=4 NVK_PROBE_INTERLOCK_CTRL=2" lock-sum lock-hash lock-disjoint
fi
if has 4; then
  one "stage 4: the ticket read" "$PROBE" "NVK_PROBE_INTERLOCK=1 NAK_PROBE_INTERLOCK=3" lock-tickets lock-sum lock-hash lock-disjoint
  one "stage 4: the ticket read and the control method (2)" "$PROBE" "NVK_PROBE_INTERLOCK=1 NAK_PROBE_INTERLOCK=3 NVK_PROBE_INTERLOCK_CTRL=2" lock-tickets lock-sum lock-hash lock-disjoint
  one "stage 4: the ticket read and the control method (6, 8x8 tiles)" "$PROBE" "NVK_PROBE_INTERLOCK=1 NAK_PROBE_INTERLOCK=3 NVK_PROBE_INTERLOCK_CTRL=6" lock-tickets lock-sum lock-hash
fi
if has 5; then
  # plan-2: the tickets fragment by fragment (by quad), the runs an ordering must pass, and plan-1's wait where it can be
  # exact, its words in device-local memory and then host-visible
  one "stage 5: the tickets by quad, control 6" "$PROBE" "NVK_PROBE_INTERLOCK=1 NAK_PROBE_INTERLOCK=3 NVK_PROBE_INTERLOCK_CTRL=6 PROBE_TS=2 PROBE_REPEAT=1" rec-partial rec-rects rec-full rec-wrap order-rects order-partial order-wrap order-msaa
  one "stage 5: the tickets by quad, control 6, dispenser 0:100" "$PROBE" "NVK_PROBE_INTERLOCK=1 NAK_PROBE_INTERLOCK=3 NVK_PROBE_INTERLOCK_CTRL=6 NVK_PROBE_TICKET=0:100 PROBE_TS=2 PROBE_REPEAT=2 PROBE_ANALYSE_ALL=1" rec-partial rec-full
  one "stage 5: plan-1's wait, device-local words" "$PROBE" "NVK_PROBE_INTERLOCK=1 NAK_PROBE_INTERLOCK=3 NVK_PROBE_INTERLOCK_CTRL=6" w1-full w1-msaa
  one "stage 5: plan-1's wait, host-visible words" "$PROBE" "NVK_PROBE_INTERLOCK=1 NAK_PROBE_INTERLOCK=3 NVK_PROBE_INTERLOCK_CTRL=6 PROBE_WORDS=host" w1-full w1-msaa
fi
echo "=== all stages ran"
