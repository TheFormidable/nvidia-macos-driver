#!/bin/bash
# vulkan-for-apps.sh: Vulkan applications on the driver's NVK directly, without MoltenVK in between. install.sh runs
# --install on every install (on by default, after 3.0.51); NULLMOTH_VULKAN_DIRECT=0 at install time runs --remove instead.
#
#   sudo bash vulkan-for-apps.sh --install [--with-loader <libvulkan.1.dylib>]
#                                              register NVK with the Vulkan loader and install nvk-run
#   sudo bash vulkan-for-apps.sh --remove      undo it (a loader that is not ours is never touched)
#        bash vulkan-for-apps.sh --status      say what is installed
#
# What --install does:
# 1. Writes one loader manifest, <prefix>/share/vulkan/icd.d/nullmoth_nvk_icd.json. The Vulkan loader finds manifests in
#    that folder on its own (/usr/local/share/vulkan/icd.d is on its default search path), so an application that uses
#    the loader sees the NVIDIA card through NVK with no environment variable. The manifest names the native Vulkan
#    runtime (/Library/GPUBundles/nvmtl/minecraft, tools/nvk-bridge), which copies each frame into the window on the GPU;
#    a driver without that runtime gets NVK itself, whose window layer copies frames on the CPU. Compute is the same on
#    both.
# 2. Makes <prefix>/lib/libvulkan.1.dylib the Khronos loader when no loader is there: a link to the loader the driver
#    already installs (/Library/GPUBundles/nvmtl/libvulkan.1.*.dylib), or a copy of --with-loader's file. A loader that
#    is already there (LunarG SDK, Homebrew vulkan-loader) is kept and finds the same manifest.
# 3. Installs <prefix>/bin/nvk-run, for programs that carry MoltenVK inside (llama.cpp's macOS builds, many ports):
#    `nvk-run <program> [arguments]` runs that one program with DYLD_LIBRARY_PATH on <prefix>/lib/nullmoth-nvk, where
#    libMoltenVK.dylib and libvulkan.1.dylib are the Khronos loader, and VK_DRIVER_FILES on the manifest above. Nothing
#    global: other programs never see those variables. macOS drops DYLD_LIBRARY_PATH for its own programs and for apps
#    signed with the hardened runtime; those keep the Vulkan they carry.
# It never touches the Metal path: WindowServer and Metal applications keep using the driver exactly as before.
#
# The Vulkan loader is the Khronos Vulkan-Loader (Apache-2.0, which allows redistribution with its licence text and notice
# kept; see NOTICE).
set -euo pipefail
PREFIX=${NULLMOTH_VK_PREFIX:-/usr/local}
LIBDIR=${NULLMOTH_VK_LIBDIR:-/Library/GPUBundles/nvmtl}
NVK=$LIBDIR/libvulkan_nouveau.dylib
BRIDGE=$LIBDIR/minecraft/lib/libnvk_minecraft.dylib
BRIDGE_ICD=$LIBDIR/minecraft/nvk_bridge_icd.json
DIR=$PREFIX/share/vulkan/icd.d
MANIFEST=$DIR/nullmoth_nvk_icd.json
LOADER=$PREFIX/lib/libvulkan.1.dylib
DIRECT=$PREFIX/lib/nullmoth-nvk
RUN=$PREFIX/bin/nvk-run
die() { echo "vulkan-for-apps: $*" >&2; exit 1; }
# the scratch-prefix override exists for the host test; a real install is root-only
need_root() { [ "$(id -u)" = 0 ] || [ -n "${NULLMOTH_VK_PREFIX:-}" ] || die "run with sudo"; }
# same trust rule as the plugin: a user-writable library would hand every Vulkan program to whoever can write it
trusted() { [ -n "${NULLMOTH_VK_PREFIX:-}" ] || { [ "$(stat -f %u "$1")" = 0 ] && [ -z "$(find "$1" -perm -020 -o -perm -002 2>/dev/null)" ]; }; }
# the driver's own Khronos loader (the plugin loads NVK through it; libvulkan.1.4.362.dylib since the 2.9 base), and only
# when root owns it: a system-wide link to a file someone else can write would hand them every Vulkan program
driver_loader() { local f last=""; for f in "$LIBDIR"/libvulkan.1.*.dylib; do [ -f "$f" ] && last=$f; done
  [ -n "$last" ] && trusted "$last" && echo "$last"; }
# a link this script made: it points into the driver's folder
ours() { [ -L "$1" ] && case "$(readlink "$1")" in "$LIBDIR"/*) return 0;; *) return 1;; esac; }
case "${1:-}" in
  --install)
    need_root
    [ -f "$NVK" ] || die "the driver's NVK library is not at $NVK: install the driver first"
    LIB=$NVK; API=1.3.0
    if [ -f "$BRIDGE" ] && [ -f "$BRIDGE_ICD" ]; then
      LIB=$BRIDGE
      API=$(sed -n 's/.*"api_version": *"\([0-9.]*\)".*/\1/p' "$BRIDGE_ICD" | head -1); [ -n "$API" ] || API=1.3.0
    fi
    trusted "$LIB" || die "$LIB is not root-owned and write-protected"
    # the loader first: a bad --with-loader stops before anything is written
    SRC=""
    if [ "${2:-}" = "--with-loader" ]; then
      L=${3:?--with-loader needs the path of libvulkan.1.dylib}
      [ -f "$L" ] && lipo -archs "$L" 2>/dev/null | grep -qw x86_64 || die "$L is not an x86_64 library"
      mkdir -p "$PREFIX/lib"; cp "$L" "$PREFIX/lib/.libvulkan.new" && chmod 755 "$PREFIX/lib/.libvulkan.new" \
        && mv "$PREFIX/lib/.libvulkan.new" "$LOADER" || die "could not install the loader"
      echo "installed $LOADER"
    elif SRC=$(driver_loader); then
      if [ ! -e "$LOADER" ] && [ ! -L "$LOADER" ] || ours "$LOADER"; then
        mkdir -p "$PREFIX/lib"; ln -sfn "$SRC" "$LOADER" || die "could not link the loader"
        echo "linked $LOADER -> $SRC"
      else
        echo "kept the loader already at $LOADER"
      fi
    else
      echo "NOTE: the driver has no Khronos loader at $LIBDIR/libvulkan.1.*.dylib; applications need their own"
    fi
    mkdir -p "$DIR"
    tmp=$(mktemp "$DIR/.nullmoth.XXXXXX")
    printf '{\n  "file_format_version": "1.0.0",\n  "ICD": {\n    "library_path": "%s",\n    "api_version": "%s"\n  }\n}\n' "$LIB" "$API" > "$tmp"
    chmod 644 "$tmp"; mv "$tmp" "$MANIFEST"   # atomic: a loader never sees half a manifest
    echo "installed $MANIFEST ($( [ "$LIB" = "$BRIDGE" ] && echo "native runtime" || echo "NVK" ))"
    # nvk-run: the loader under the two names a program may carry, and the launcher
    [ -n "$SRC" ] || SRC=$LOADER
    if [ -e "$SRC" ]; then
      mkdir -p "$DIRECT" "$PREFIX/bin"
      ln -sfn "$SRC" "$DIRECT/libvulkan.1.dylib"; ln -sfn "$SRC" "$DIRECT/libMoltenVK.dylib"
      tmp=$(mktemp "$PREFIX/bin/.nvk-run.XXXXXX")
      cat > "$tmp" <<EOF
#!/bin/sh
# nvk-run <program> [arguments]: run one program on the driver's NVK directly instead of MoltenVK. Written by
# vulkan-for-apps.sh. A program that carries libMoltenVK.dylib or libvulkan.1.dylib gets the Khronos loader in their
# place, and the loader sees only the driver's Vulkan. macOS drops DYLD_LIBRARY_PATH for its own programs and for apps
# signed with the hardened runtime; those keep the Vulkan they carry.
[ \$# -gt 0 ] || { echo "usage: nvk-run <program> [arguments]" >&2; exit 2; }
DYLD_LIBRARY_PATH="$DIRECT\${DYLD_LIBRARY_PATH:+:\$DYLD_LIBRARY_PATH}"
VK_DRIVER_FILES="$MANIFEST"
VK_ICD_FILENAMES="$MANIFEST"
export DYLD_LIBRARY_PATH VK_DRIVER_FILES VK_ICD_FILENAMES
exec "\$@"
EOF
      chmod 755 "$tmp"; mv "$tmp" "$RUN"
      echo "installed $RUN"
    else
      echo "NOTE: no loader to give nvk-run; it was not installed"
    fi ;;
  --remove)
    need_root
    rm -f "$MANIFEST" "$RUN" "$DIRECT/libvulkan.1.dylib" "$DIRECT/libMoltenVK.dylib"
    rmdir "$DIRECT" 2>/dev/null || true
    if ours "$LOADER"; then rm -f "$LOADER"; echo "removed the loader link $LOADER"; fi
    echo "removed $MANIFEST and $RUN" ;;
  --status)
    if [ -f "$MANIFEST" ]; then echo "manifest: installed ($MANIFEST -> $(sed -n 's/.*"library_path": *"\([^"]*\)".*/\1/p' "$MANIFEST"))"
    else echo "manifest: not installed"; fi
    if ours "$LOADER"; then echo "loader: ours ($LOADER -> $(readlink "$LOADER"))"
    elif [ -e "$LOADER" ]; then echo "loader: another one at $LOADER (kept)"
    else echo "loader: none at $LOADER"; fi
    if [ -x "$RUN" ]; then echo "nvk-run: installed ($RUN)"; else echo "nvk-run: not installed"; fi
    if [ -f "$NVK" ]; then echo "library: present ($NVK)"; else echo "library: missing ($NVK)"; fi
    if [ -f "$BRIDGE" ]; then echo "native runtime: present ($BRIDGE)"; else echo "native runtime: missing ($BRIDGE)"; fi ;;
  *) die "usage: vulkan-for-apps.sh --install | --remove | --status" ;;
esac
