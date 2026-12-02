#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# usage: tools/air-nir/plugin-run.sh NVMTLDriver NVK.dylib OUTDIR [TEST...]
#
# Runs the kernels of tools/air-nir/metal through the Metal plugin's own compute path, and the vertex and fragment pairs
# of tools/air-nir/metal-render through its render path (plugin_run.m, render_tests.h), without installing anything
# (TEST names one; "compute" or "render" all of one kind): NVMTLDriver is a development build of the plugin (build/build_plugin_dev.sh), NVK.dylib a build of NVK
# (build_nvk.sh's out dir). OUTDIR gets a bundle folder for the plugin (OUTDIR/bundle/NVMTLDriver.bundle: the plugin
# copied into Contents/MacOS, and links to the installed bundle's Info.plist, Resources, air-runtime, translator and AIR
# decoder, which are only read), the kernels as .air and .metallib (Apple's Metal compiler, as run-mac.sh compiles
# them), the harness, and what one run writes (driver.log, results.tsv, the AIR and shader caches, the plugin's
# per-dispatch GPU times, render.tsv). OUTDIR must not exist yet: every run starts with empty caches.
#
# NVMTL_AIR_NIR in the environment picks the road (unset: AIR to NIR first; 0: the SPIR-V road only);
# PLUGIN_RUN_CORRUPT=1 checks the checks. PLUGIN_RUN_NO_TRANSLATOR_LIB=1 (round 30): the bundle without the translator's
# library (the run's output says whether the process loaded it: "translator library: ..."). PLUGIN_RUN_VULKAN_INCLUDE: the Vulkan headers (default: the Mesa tree next
# to NVK.dylib). PLUGIN_RUN_INSTALLED: the installed bundle (default /Library/GPUBundles/NVMTLDriver.bundle). Exit as
# plugin_run's (3: GPU work stopped). For a result that changes from run to run, on the render tests:
# PLUGIN_RUN_TIMES=<n> runs each n times over from its setup (new resources and samplers each time),
# PLUGIN_RUN_REPEAT=<n> draws it n times with the same resources, each read back and checked, and PLUGIN_RUN_DUMP=1
# writes every attachment as read back to OUTDIR/<test>.att<i>.bin (a failed check always does).
set -uo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$HERE/../.." && pwd)
PLUGIN=${1:?usage: plugin-run.sh NVMTLDriver NVK.dylib OUTDIR [TEST...]}; NVK=${2:?}; OUT=${3:?}; shift 3
INST=${PLUGIN_RUN_INSTALLED:-/Library/GPUBundles/NVMTLDriver.bundle}
[ -e "$OUT" ] && { echo "plugin-run.sh: $OUT exists; each run needs a new folder" >&2; exit 2; }
VKINC=${PLUGIN_RUN_VULKAN_INCLUDE:-$(cd "$(dirname "$NVK")" && pwd)/mesa/include}
[ -f "$VKINC/vulkan/vulkan_core.h" ] || { echo "plugin-run.sh: no Vulkan headers in $VKINC" >&2; exit 2; }
[ -d "$INST/Contents/MacOS/air-runtime" ] || { echo "plugin-run.sh: no air-runtime in $INST" >&2; exit 2; }
B=$OUT/bundle/NVMTLDriver.bundle/Contents
mkdir -p "$B/MacOS" "$OUT/air" || exit 2
cp "$PLUGIN" "$B/MacOS/NVMTLDriver" || exit 2
ln -s "$INST/Contents/Info.plist" "$B/Info.plist"
ln -s "$INST/Contents/Resources" "$B/Resources"
for f in "$INST"/Contents/MacOS/*; do
  n=$(basename "$f"); [ "$n" = NVMTLDriver ] && continue
  # round 30: PLUGIN_RUN_NO_TRANSLATOR_LIB=1 leaves the translator's library out of the bundle (a road without it)
  [ "$n" = libnvmtl_translate.dylib ] && [ "${PLUGIN_RUN_NO_TRANSLATOR_LIB:-}" = 1 ] && continue
  ln -s "$f" "$B/MacOS/$n"
done
for f in "$HERE"/metal/*.metal "$HERE"/metal-render/*.metal; do
  n=$(basename "$f" .metal); flags=
  [ "$n" = fmath_precise ] && flags=-fno-fast-math
  [ "$n" = r_handlechoice ] && flags=-O0   # the choice of handles stays a switch on a literal, as Apple's GL leaves it
  [ "$n" = r_k31_fx ] && flags=-fno-strict-aliasing   # round 31: no !tbaa in the effect (r_k31md_fx has them)
  xcrun -sdk macosx metal $flags -c -o "$OUT/air/$n.air" "$f" || { echo "plugin-run.sh: $n.metal does not compile" >&2; exit 2; }
  xcrun -sdk macosx metallib -o "$OUT/air/$n.metallib" "$OUT/air/$n.air" || { echo "plugin-run.sh: $n.metallib not made" >&2; exit 2; }
done
# r_nospace: r_buffers with air.address_space taken out of every buffer's metadata, as the GL-to-Metal compiler emits
# its buffers (the pointer type says the address space)
xcrun -sdk macosx metal -S -emit-llvm -o "$OUT/air/r_nospace.ll" "$HERE/metal-render/r_buffers.metal" &&
  sed -E -i '' '/air\.buffer/s/!"air\.address_space", i32 [0-9]+, //' "$OUT/air/r_nospace.ll" &&
  ! grep -q 'air\.address_space' "$OUT/air/r_nospace.ll" &&
  xcrun -sdk macosx metal -c -o "$OUT/air/r_nospace.air" "$OUT/air/r_nospace.ll" &&
  xcrun -sdk macosx metallib -o "$OUT/air/r_nospace.metallib" "$OUT/air/r_nospace.air" ||
  { echo "plugin-run.sh: r_nospace not made" >&2; exit 2; }
# r_oob_nospace: r_oob so made (the bounds-checked descriptor with the address space taken from the pointer type)
xcrun -sdk macosx metal -S -emit-llvm -o "$OUT/air/r_oob_nospace.ll" "$HERE/metal-render/r_oob.metal" &&
  sed -E -i '' '/air\.buffer/s/!"air\.address_space", i32 [0-9]+, //' "$OUT/air/r_oob_nospace.ll" &&
  ! grep -q 'air\.address_space' "$OUT/air/r_oob_nospace.ll" &&
  xcrun -sdk macosx metal -c -o "$OUT/air/r_oob_nospace.air" "$OUT/air/r_oob_nospace.ll" &&
  xcrun -sdk macosx metallib -o "$OUT/air/r_oob_nospace.metallib" "$OUT/air/r_oob_nospace.air" ||
  { echo "plugin-run.sh: r_oob_nospace not made" >&2; exit 2; }
# tex_pixwrap: its pixel-coordinate samplers' state words rewritten, clamp_to_edge to repeat and clamp_to_zero to
# mirrored_repeat (Metal's compiler allows neither with coord::pixel; the translator emulates both)
xcrun -sdk macosx metal -S -emit-llvm -o "$OUT/air/tex_pixwrap.ll" "$HERE/metal/tex_pixwrap.metal" &&
  perl -i -pe 's/(\@__air_sampler_state\S* = internal addrspace\(2\) constant \[2 x i64\] \[i64 )(\d+)/$1 . ((($2 & 0x1ff) == 0x49) ? (($2 & ~0x1ff) | 0x92) : (($2 & 0x1ff) == 0) ? (($2 & ~0x1ff) | 0xdb) : $2)/e' "$OUT/air/tex_pixwrap.ll" &&
  [ "$(perl -ne 'print "$1\n" if /\@__air_sampler_state\S* = internal addrspace\(2\) constant \[2 x i64\] \[i64 (\d+)/' "$OUT/air/tex_pixwrap.ll" |
       perl -ne '$n++ if (($_ & 0x1ff) == 0x92 || ($_ & 0x1ff) == 0xdb); END { print $n + 0 }')" = 4 ] &&
  xcrun -sdk macosx metal -c -o "$OUT/air/tex_pixwrap.air" "$OUT/air/tex_pixwrap.ll" &&
  xcrun -sdk macosx metallib -o "$OUT/air/tex_pixwrap.metallib" "$OUT/air/tex_pixwrap.air" ||
  { echo "plugin-run.sh: tex_pixwrap not made" >&2; exit 2; }
# tex_aref: its texture array argument an array_ref, as MPS's kernels carry one: the type name, and no literal count
# after its index (MPS's is a global a function constant sets, which the translator does not hold the type to); the
# Metal compiler folds a constant global back into a literal, so the count operand is 1
xcrun -sdk macosx metal -S -emit-llvm -o "$OUT/air/tex_aref.ll" "$HERE/metal/tex_aref.metal" &&
  sed -E -i '' -e 's/!"array<texture2d<float, sample>, 4>"/!"array_ref<texture2d<float, sample>>"/' \
    -e 's/(!"air.texture", !"air.location_index", i32 1, )i32 4,/\1i32 1,/' "$OUT/air/tex_aref.ll" &&
  grep -q '!"air.location_index", i32 1, i32 1, !"air.sample", !"air.arg_type_name", !"array_ref<texture2d<float, sample>>"' "$OUT/air/tex_aref.ll" &&
  xcrun -sdk macosx metal -c -o "$OUT/air/tex_aref.air" "$OUT/air/tex_aref.ll" &&
  xcrun -sdk macosx metallib -o "$OUT/air/tex_aref.metallib" "$OUT/air/tex_aref.air" ||
  { echo "plugin-run.sh: tex_aref not made" >&2; exit 2; }
# r_texlocal: its texture stored into the local structure as RenderBox's AIR stores it, a pointer store (this Metal
# compiler copies the member as a ptrtoint and an i64 store): built at -O1, whose default constructor's store of a null
# texture is made the argument's, the integer copy taken out
xcrun -sdk macosx metal -O1 -S -emit-llvm -o "$OUT/air/r_texlocal.ll" "$HERE/metal-render/r_texlocal.metal" &&
  perl -0 -i -pe 's/(store %struct\._texture_2d_t addrspace\(1\)\* )%\d+(, %struct\._texture_2d_t addrspace\(1\)\*\* %\d+)/${1}%2$2/; s/\n  store i64 %\d+, i64\* %\d+, align 8\n/\n/; s/= ptrtoint %struct\._texture_2d_t addrspace\(1\)\* %2 to i64/= add i64 0, 0/' "$OUT/air/r_texlocal.ll" &&
  grep -q 'store %struct._texture_2d_t addrspace(1)\* %2, ' "$OUT/air/r_texlocal.ll" &&
  ! grep -q 'store i64 \|ptrtoint' "$OUT/air/r_texlocal.ll" &&
  xcrun -sdk macosx metal -c -o "$OUT/air/r_texlocal.air" "$OUT/air/r_texlocal.ll" &&
  xcrun -sdk macosx metallib -o "$OUT/air/r_texlocal.metallib" "$OUT/air/r_texlocal.air" ||
  { echo "plugin-run.sh: r_texlocal not made" >&2; exit 2; }
# PLUGIN_RUN_EXTRA_AIR: a folder of more .metallib files for the tests that name them (r_qcblit: qc_blit.metallib, made
# from QuartzCore's own functions, which are not in this tree)
if [ -n "${PLUGIN_RUN_EXTRA_AIR:-}" ]; then cp "$PLUGIN_RUN_EXTRA_AIR"/*.metallib "$OUT/air/" || exit 2; fi
clang -O1 -fno-objc-arc -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -Wno-missing-field-initializers \
  -I"$ROOT/nvk/air" -I"$VKINC" -framework Foundation -framework Metal -framework IOKit \
  -o "$OUT/plugin_run" "$HERE/plugin_run.m" || { echo "plugin-run.sh: plugin_run does not build" >&2; exit 2; }
# round 31: PLUGIN_RUN_LINKM=<list>: the linked functions' measure instead of the tests (plugin_run.m run_linkm, the
# plugin's own nvmtl_link_stage, the production path): metal-linkm's effects compiled beside the tests, then each line of
# the list in a process of its own (cold: its own caches, the translator's library not yet opened) in OUTDIR/linkm/<n>/;
# one line each here, "linkm <n> rc=<rc> <function> <linked> <ok or why>" (rc 139: the process crashed). Exit: the
# highest rc other than 0 and 1.
if [ -n "${PLUGIN_RUN_LINKM:-}" ]; then
  for f in "$HERE"/metal-linkm/*.metal; do
    n=$(basename "$f" .metal)
    xcrun -sdk macosx metal -c -o "$OUT/air/$n.air" "$f" && xcrun -sdk macosx metallib -o "$OUT/air/$n.metallib" "$OUT/air/$n.air" ||
      { echo "plugin-run.sh: $n.metal not made" >&2; exit 2; }
  done
  i=0; rc=0
  while IFS= read -r line; do
    case "$line" in ''|'#'*) continue;; esac
    i=$((i+1)); d="$OUT/linkm/$i"; mkdir -p "$d"; printf '%s\n' "$line" > "$d/list.txt"
    PLUGIN_RUN_LINKM="$d/list.txt" "$OUT/plugin_run" "$B/MacOS/NVMTLDriver" "$NVK" "$OUT/air" "$d" > "$d/out.txt" 2>&1; r=$?
    echo "linkm $i rc=$r $(grep '^LINKM' "$d/out.txt" | cut -f2- | tr '\t' ' ')"
    [ $r -le 1 ] || [ $r -le $rc ] || rc=$r
  done < "$PLUGIN_RUN_LINKM"
  exit $rc
fi
# every pipeline is compiled (plugin_run turns Mesa's disk cache off), and the caches are OUTDIR's
"$OUT/plugin_run" "$B/MacOS/NVMTLDriver" "$NVK" "$OUT/air" "$OUT" "$@"
