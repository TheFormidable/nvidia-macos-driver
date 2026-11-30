#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# kept-port-stress/run_chain.sh OUTDIR NVK TRANSLATOR AIRSWEEP [LLVM] (round 21, part C1b): gen_chain.py's modules
# (LLVM text: no compiler, so this runs on Linux too, with a host build of NVK and of the translator) through airsweep
# with the kept buffers compared. For each module OUTDIR/result.txt says what the port said (chain: it decided the
# buffer with a helper past the plan's budget, part 7; refuse: it asks the translator; other: another part decided),
# against what gen_chain.py expects (any, for its random helpers: whatever the port says), and checks the translator's
# side of the claim:
# - a KSELF line must end in SAME (the frontend's own answer is the translator's);
# - where the port says chain, the translator's construction selected no function ("construct: selected=0", its
#   METAL2VULKAN_RETRY_DEBUG line) and its module holds only the conditional branches outside that helper (the count
#   gen_chain.py gives per module: the caller's own, another helper's) and no OpSwitch.
# LLVM defaults to the installed bundle's; on Linux give a libLLVM 18 (with LLVMGetICmpSameSign, or a shim of it).
# Nothing runs on the GPU.
set -uo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); OUT=${1:?outdir}; NVK=${2:?nvk}; X=${3:?translator}; SW=${4:?airsweep}
LLVM=${5:-/Library/GPUBundles/NVMTLDriver.bundle/Contents/MacOS/air-runtime/libLLVM.dylib}
mkdir -p "$OUT" && cd "$OUT" || exit 2
python3 -I "$HERE/${GEN:-gen_chain.py}" "$PWD/ll" || exit 2
: > result.txt
bad=0
while IFS=$'\t' read -r f expect own fc; do
  n=$(basename "$f" .ll); rm -rf "spv/$n"; mkdir -p "spv/$n"
  if [ "${fc:--}" = - ]; then echo "$f" > one.txt; else printf '%s\tfm\t%s\n' "$f" "$fc" > one.txt; fi
  MESA_SHADER_CACHE_DISABLE=true NVMTL_AIR_NIR_DEBUG=1 AIRSWEEP_KEPT_ALL=1 METAL2VULKAN_RETRY_DEBUG=1 \
    AIRSWEEP_SPV_DIR="$PWD/spv/$n" "$SW" --reflect "$NVK" "$LLVM" "$X" one.txt > "spv/$n/log.txt" 2>&1
  line=$(grep -m1 'kept buffers:' "spv/$n/log.txt")
  part7=$(sed -En 's/.*part 7 (0x[0-9a-f]+|0)[,)].*/\1/p' <<< "$line")  # ERE: BSD sed has no \| in a basic one
  why=$(sed -n 's/.*not ported: \(.*\))$/\1/p' <<< "$line")
  kself=$(grep -m1 '^KSELF' "spv/$n/log.txt" | awk -F'\t' '{print $NF}')
  if [ -n "$part7" ] && [ "$part7" != 0 ]; then said=chain
  elif grep -q '^DSC' "spv/$n/log.txt"; then said=refuse
  elif [ -n "$kself" ]; then said=other
  else said=none; fi
  selected=$(sed -n 's/.*construct: selected=\([0-9]*\).*/\1/p' "spv/$n/log.txt" | head -1)
  # the conditional branches and switches of the translator's module (OpBranchConditional 250, OpSwitch 251)
  br=$(python3 -I - "spv/$n" <<'EOF'
import glob, struct, sys
c = s = 0
for path in sorted(glob.glob(sys.argv[1] + '/*.spv')):
    w = open(path, 'rb').read()
    w = struct.unpack('<%dI' % (len(w) // 4), w[:len(w) // 4 * 4])
    i = 5
    while i < len(w) and (w[i] >> 16):
        c += (w[i] & 0xffff) == 250
        s += (w[i] & 0xffff) == 251
        i += w[i] >> 16
print('%d/%d' % (c, s))
EOF
)
  ok=ok
  [ "$said" = "$expect" ] || { [ "$expect" = any ] && [ "$said" != none ]; } || ok=FAIL
  [ -z "$kself" ] || [ "$kself" = SAME ] || ok=FAIL
  if [ "$said" = chain ]; then [ "$selected" = 0 ] && [ "$br" = "$own/0" ] || ok=FAIL; fi
  [ "$ok" = ok ] || bad=$((bad + 1))
  printf '%s\t%s\texpect %s\tsaid %s\tkself %s\tselected %s\tbranches %s\t%s\n' "$ok" "$n" "$expect" "$said" "${kself:--}" \
    "${selected:--}" "$br" "$why" >> result.txt
done < ll/cases.txt
echo "modules $(wc -l < result.txt | tr -d ' '), failed $bad, chain $(grep -c 'said chain' result.txt), refuse $(grep -c 'said refuse' result.txt)"
[ "$bad" = 0 ]
