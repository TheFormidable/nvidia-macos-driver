#!/bin/bash
# Host test for package/vulkan-for-apps.sh in a scratch prefix. Every arm is a sentence; exit 0 only when all hold.
S=$(cd "$(dirname "$0")/.." && pwd)/package/vulkan-for-apps.sh
T=$(mktemp -d "${TMPDIR:-/tmp}/test_vulkan_for_apps.XXXXXX") || exit 2; trap 'rm -rf "$T"' EXIT
export NULLMOTH_VK_PREFIX=$T/prefix NULLMOTH_VK_LIBDIR=$T/lib
fail=0
arm() { if "${@:2}"; then echo "ok    $1"; else echo "FAIL  $1"; fail=1; fi; }
runs() { bash "$S" "$@" >/dev/null 2>&1; }
refuses() { ! bash "$S" "$@" >/dev/null 2>&1; }
M=$T/prefix/share/vulkan/icd.d/nullmoth_nvk_icd.json

arm "install without the driver's NVK library stops and writes nothing" bash -c "! bash '$S' --install >/dev/null 2>&1 && [ ! -e '$T/prefix' ]"
mkdir -p "$T/lib"; : > "$T/lib/libvulkan_nouveau.dylib"
arm "install with the library present succeeds" runs --install
arm "the manifest is valid JSON naming the NVK library" python3 -c "import json; d=json.load(open('$M')); assert d['ICD']['library_path']=='$T/lib/libvulkan_nouveau.dylib' and d['file_format_version']=='1.0.0'"
arm "no temporary file is left in the loader folder" bash -c "[ \$(ls -A '$T/prefix/share/vulkan/icd.d' | wc -l) -eq 1 ]"
arm "installing twice is harmless" runs --install
arm "status reports it installed" bash -c "bash '$S' --status | grep -q 'manifest: installed'"
printf 'int nullmoth_test_symbol;\n' > "$T/l.c"; cc -arch x86_64 -dynamiclib "$T/l.c" -o "$T/libvulkan.1.dylib"
printf 'int arm64only;\n' > "$T/a.c"; cc -arch arm64 -dynamiclib "$T/a.c" -o "$T/arm.dylib"
arm "a missing loader file is refused and nothing is copied" bash -c "! bash '$S' --install --with-loader '$T/missing.dylib' >/dev/null 2>&1 && [ ! -e '$T/prefix/lib' ]"
arm "an arm64-only loader is refused" bash -c "! bash '$S' --install --with-loader '$T/arm.dylib' >/dev/null 2>&1 && [ ! -e '$T/prefix/lib' ]"
arm "an x86_64 loader is installed with the manifest" bash -c "bash '$S' --install --with-loader '$T/libvulkan.1.dylib' >/dev/null 2>&1 && [ -x '$T/prefix/lib/libvulkan.1.dylib' ] && [ -f '$M' ]"
runs --remove
arm "remove deletes the manifest" bash -c "[ ! -e '$M' ]"
arm "removing when absent is harmless" runs --remove
arm "an unknown switch is refused" refuses --bogus

# install.sh runs --install by default: the native runtime, the driver's own loader and nvk-run
rm -rf "$T/prefix"
mkdir -p "$T/lib/minecraft/lib"; : > "$T/lib/minecraft/lib/libnvk_minecraft.dylib"; : > "$T/lib/libvulkan.1.4.362.dylib"
printf '{\n  "file_format_version": "1.0.0",\n  "ICD": {\n    "library_path": "./lib/libnvk_minecraft.dylib",\n    "api_version": "1.4.363"\n  }\n}\n' > "$T/lib/minecraft/nvk_bridge_icd.json"
arm "with the native runtime present, install succeeds" runs --install
arm "the manifest names the native runtime with its Vulkan version" python3 -c "import json; d=json.load(open('$M')); assert d['ICD']['library_path']=='$T/lib/minecraft/lib/libnvk_minecraft.dylib' and d['ICD']['api_version']=='1.4.363'"
arm "with no loader in the prefix, the driver's loader is linked there" bash -c "[ \"\$(readlink '$T/prefix/lib/libvulkan.1.dylib')\" = '$T/lib/libvulkan.1.4.362.dylib' ]"
arm "nvk-run's folder gives the loader as libMoltenVK.dylib and libvulkan.1.dylib" bash -c "[ \"\$(readlink '$T/prefix/lib/nullmoth-nvk/libMoltenVK.dylib')\" = '$T/lib/libvulkan.1.4.362.dylib' ] && [ \"\$(readlink '$T/prefix/lib/nullmoth-nvk/libvulkan.1.dylib')\" = '$T/lib/libvulkan.1.4.362.dylib' ]"
arm "nvk-run sets the loader folder and the manifest for the program it runs" bash -c "o=\$(DYLD_LIBRARY_PATH=/x '$T/prefix/bin/nvk-run' env) && echo \"\$o\" | grep -qx 'DYLD_LIBRARY_PATH=$T/prefix/lib/nullmoth-nvk:/x' && echo \"\$o\" | grep -qx 'VK_DRIVER_FILES=$M' && echo \"\$o\" | grep -qx 'VK_ICD_FILENAMES=$M'"
arm "nvk-run with no program prints its usage and exits 2" bash -c "'$T/prefix/bin/nvk-run' >/dev/null 2>&1; [ \$? = 2 ]"
arm "status names the runtime, our loader and nvk-run" bash -c "o=\$(bash '$S' --status) && echo \"\$o\" | grep -q 'libnvk_minecraft' && echo \"\$o\" | grep -q 'loader: ours' && echo \"\$o\" | grep -q 'nvk-run: installed'"
runs --remove
arm "remove deletes the manifest, nvk-run, its folder and our loader link" bash -c "[ ! -e '$M' ] && [ ! -e '$T/prefix/bin/nvk-run' ] && [ ! -e '$T/prefix/lib/nullmoth-nvk' ] && [ ! -e '$T/prefix/lib/libvulkan.1.dylib' ] && [ ! -L '$T/prefix/lib/libvulkan.1.dylib' ]"
mkdir -p "$T/prefix/lib"; echo other > "$T/prefix/lib/libvulkan.1.dylib"
arm "a loader that is already there is kept on install" bash -c "bash '$S' --install >/dev/null 2>&1 && [ ! -L '$T/prefix/lib/libvulkan.1.dylib' ] && grep -qx other '$T/prefix/lib/libvulkan.1.dylib'"
arm "nvk-run still gets the driver's loader" bash -c "[ \"\$(readlink '$T/prefix/lib/nullmoth-nvk/libMoltenVK.dylib')\" = '$T/lib/libvulkan.1.4.362.dylib' ]"
arm "remove keeps a loader that is not ours" bash -c "bash '$S' --remove >/dev/null 2>&1 && grep -qx other '$T/prefix/lib/libvulkan.1.dylib'"
if [ $fail = 0 ]; then echo "PASS all arms"; fi
exit $fail
