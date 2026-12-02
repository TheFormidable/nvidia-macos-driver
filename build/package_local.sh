#!/bin/bash
# package_local.sh <base package> <build out dir> <package dir>: a package tree that package/install.sh accepts, made
# from a release package and the parts this checkout just built (./build.sh package runs it).
#
# Why a base package: a package cannot be made from this repository alone. install.sh refuses a package without
# nullmoth-runtime-check(.sh) and fails without nvmtl-allow.txt, and the plugin bundle's Info.plist and air-runtime, the
# nine video libraries, libvulkan 1.4.362, nvk_icd.json and nvrm610.conf have no source here (docs/PROVENANCE.md). The
# release itself starts each package from the previous one and replaces what it rebuilds; this does the same.
#
#   <base package>   nullmoth-nvidia-2.9.tar.gz, or its unpacked pkgroot folder. Refused: another release, and a base
#                    that holds anything but folders, plain files and links to a file beside them
#   <build out dir>  ./build.sh's out/ folder (kexts/, nvk/, nvkbridge/, xlate/, plugin/, nvencvt/, userland/, ...)
#   <package dir>    gets base/ (the unpacked base), pkgroot/ (the result) and the tarball
# Environment: NM_BASE_PACKAGE_SHA256 (checked when set), NM_PACKAGE_VERSION (written to VERSION when set; install.sh
# keeps only digits and dots; ./build.sh package always sets it, by default to CHANGELOG.md's top release, and run
# alone without it this keeps the base package's VERSION), NM_PACKAGE_NAME (tarball name, default nullmoth-nvidia-local.tar.gz), NM_BUILD_INFO
# (a text file copied to NULLMOTH-LOCAL-BUILD.txt in the package).
#
# Every replaced file gets its SHA256SUMS line refreshed (check_package.sh does not compare hashes, install.sh does);
# a replaced kext or bundle loses the lines of its old files first. package/finish_package.sh then stages libnvencvt,
# the AIR decoder, NMSMN with this build's ryzenadj, the boost daemon and the Vulkan loader, reseals the plugin bundle
# and runs check_package.sh; the last check here is the one install.sh makes: shasum --strict -c SHA256SUMS.
set -euo pipefail
BASEPKG=${1:?base package (tarball or pkgroot folder)}; OUT=${2:?build out dir}; PKG=${3:?package dir}
HERE=$(cd "$(dirname "$0")/.." && pwd); P=$HERE/package
mkdir -p "$PKG"; PKG=$(cd "$PKG" && pwd); OUT=$(cd "$OUT" && pwd)
stop() { echo "STOP: $*"; exit 1; }
BASE_RELEASE=2.9   # the release package this tree replaces parts of (docs/PROVENANCE.md lists what it keeps from it)

# 1. the base
if [ -f "$BASEPKG" ]; then
  if [ -n "${NM_BASE_PACKAGE_SHA256:-}" ]; then
    got=$(shasum -a 256 "$BASEPKG" | cut -d' ' -f1)
    [ "$got" = "$NM_BASE_PACKAGE_SHA256" ] || stop "$BASEPKG has SHA-256 $got, not NM_BASE_PACKAGE_SHA256=$NM_BASE_PACKAGE_SHA256"
  fi
  rm -rf "$PKG/base"; mkdir -p "$PKG/base"
  tar -xzf "$BASEPKG" -C "$PKG/base" || stop "could not unpack $BASEPKG"
  B=$(find "$PKG/base" -maxdepth 2 -type f -name install.sh | sed -n 1p)
  [ -n "$B" ] || stop "$BASEPKG holds no install.sh: not a release package"
  B=$(dirname "$B")
elif [ -d "$BASEPKG" ]; then
  B=$(cd "$BASEPKG" && pwd)
else
  stop "$BASEPKG is neither a file nor a folder"
fi
# The base is a file somebody downloaded or was given. Everything below writes into a copy of it by fixed names (cp,
# chmod, mkdir -p, printf >, rm -rf, ditto), and `cp -pR` copies its links as links: a link in it would carry those
# writes out of the package folder (SHA256SUMS.new -> ~/.zshrc, Library/NullMoth/boost -> ~), and the base check below
# reads only the files its SHA256SUMS lists. A release package holds folders, plain files and links to a file beside
# them (nvmtl/libvulkan.dylib -> libvulkan.1.dylib); anything else is refused before the first write.
while IFS= read -r l; do
  case "$(readlink "$l")" in */*|.|..|'') stop "the base package holds a link that leaves its folder: ${l#"$B"/} -> $(readlink "$l") (not a release package)" ;; esac
done < <(find "$B" -type l)
odd=$(find "$B" ! -type f ! -type d ! -type l -print | sed -n 1p)
[ -z "$odd" ] || stop "the base package holds a device, pipe or socket: ${odd#"$B"/} (not a release package)"
odd=$(find "$B" -type f \( -perm -4000 -o -perm -2000 \) -print | sed -n 1p)
[ -z "$odd" ] || stop "the base package holds a set-user-id or set-group-id file: ${odd#"$B"/} (not a release package)"
for f in install.sh SHA256SUMS nullmoth-runtime-check.sh Library/GPUBundles/nvmtl-allow.txt Library/GPUBundles/NVMTLDriver.bundle/Contents/Info.plist; do
  [ -e "$B/$f" ] || stop "the base package has no $f (it must be a NullMoth release package; see docs/BUILDING.md)"
done
( cd "$B" && shasum -a 256 --strict -c SHA256SUMS --quiet ) || stop "the base package does not match its own SHA256SUMS"
# The release this tree's package is staged onto. Another release's files that have no source here (the plugin bundle's
# Info.plist, air-runtime, the video libraries, nvk_icd.json) would ship beside this build's, under this build's version.
bv=$(sed -n 1p "$B/VERSION" 2>/dev/null || true)
[ "$bv" = "$BASE_RELEASE" ] || stop "the base package is release ${bv:-unknown (it has no VERSION)}, not $BASE_RELEASE, the release this checkout's package is staged onto (docs/BUILDING.md)"
echo "base package: $BASEPKG ($(sed -n 1p "$B/VERSION" 2>/dev/null || echo 'no VERSION'))"

# 2. a fresh copy
R=$PKG/pkgroot
rm -rf "$R"; cp -pR "$B" "$R"
S=$R/SHA256SUMS
drop_lines() {   # <rel dir>: remove every SHA256SUMS line under it (both spellings)
  awk -v a="$1/" -v b="./$1/" '{ p = substr($0, 67) } !(index(p, a) == 1 || index(p, b) == 1)' "$S" > "$S.new" && mv -f "$S.new" "$S"
}
refresh_tree() {   # <rel dir>: a line for every regular file under it
  local list=() f
  while IFS= read -r f; do list+=( "$f" ); done < <(cd "$R" && find "$1" -type f | LC_ALL=C sort)
  [ ${#list[@]} -gt 0 ] || stop "$1 is empty"
  bash "$P/sums_refresh.sh" "$R" "${list[@]}"
}
put_file() {   # <src> <rel> [mode]
  [ -f "$1" ] || stop "$1 was not built"
  mkdir -p "$(dirname "$R/$2")"; cp -p "$1" "$R/$2"; chmod "${3:-644}" "$R/$2"
  bash "$P/sums_refresh.sh" "$R" "$2"; echo "replaced $2"
}
put_signed() {   # <src> <rel>: a Mach-O outside a kext, signed ad hoc (check_package.sh requires a signature)
  [ -f "$1" ] || stop "$1 was not built"
  mkdir -p "$(dirname "$R/$2")"; cp -p "$1" "$R/$2"; chmod 755 "$R/$2"
  codesign -f -s - "$R/$2" >/dev/null 2>&1 || stop "could not sign $2"
  bash "$P/sums_refresh.sh" "$R" "$2"; echo "replaced $2 (signed ad hoc)"
}
put_kext() {   # <src.kext> <rel.kext>: the whole bundle; signed ad hoc when the base's copy was signed
  [ -f "$1/Contents/Info.plist" ] || stop "$1 was not built"
  local signed=0
  [ -d "$R/$2/Contents/_CodeSignature" ] && signed=1
  drop_lines "$2"; rm -rf "${R:?}/$2"; mkdir -p "$(dirname "$R/$2")"; cp -pR "$1" "$R/$2"
  if [ "$signed" = 1 ]; then codesign --force --sign - "$R/$2" >/dev/null 2>&1 || stop "could not sign $2"; fi
  refresh_tree "$2"
  if [ "$signed" = 1 ]; then echo "replaced $2 (signed ad hoc, as the base one was)"; else echo "replaced $2"; fi
}

# 3. what this checkout builds
put_file "$P/install.sh" install.sh 755
put_file "$P/uninstall.sh" uninstall.sh 755
put_file "$P/fw_fetch.sh" fw_fetch.sh 755
put_file "$P/vulkan-for-apps.sh" vulkan-for-apps.sh 755   # install.sh runs it by default (Vulkan applications on NVK)
for s in safari_gpu_copy.sh boost_daemon.sh dmc_fetch.sh dmc_pins.sh nm-dmc-load.sh; do
  if [ -f "$R/$s" ]; then put_file "$P/$s" "$s" 755; fi
done
D=$OUT/dlss-pkg
put_file "$D/dlss_fetch.sh" dlss_fetch.sh 755
put_file "$D/dlss/dlss_cache" dlss/dlss_cache 755
put_file "$D/dlss/nm_unzstd" dlss/nm_unzstd 755
put_file "$D/dlss/nm_unzstd.LICENSE" dlss/nm_unzstd.LICENSE
put_file "$D/dlss/assertfail_trap.ptx" dlss/assertfail_trap.ptx
put_kext "$OUT/kexts/nvrm/NVRM.kext" Library/Extensions/NVRM.kext
put_kext "$OUT/kexts/fb/NVRMFB.kext" Library/Extensions/NVRMFB.kext
put_kext "$OUT/kexts/agdc/NVRMAGDC.kext" Library/Extensions/NVRMAGDC.kext
put_kext "$OUT/kexts/accel/NVAccel.kext" Library/NullMoth/kexts/15/NVAccel.kext
put_kext "$OUT/kexts/accel26/NVAccel.kext" Library/NullMoth/kexts/26/NVAccel.kext
if [ -f "$OUT/selector/NVPrimarySelector.kext/Contents/Info.plist" ] && [ -d "$R/Library/Extensions/NVPrimarySelector.kext" ]; then
  put_kext "$OUT/selector/NVPrimarySelector.kext" Library/Extensions/NVPrimarySelector.kext
  codesign --force --sign - "$R/Library/Extensions/NVPrimarySelector.kext" >/dev/null 2>&1 || stop "could not sign NVPrimarySelector.kext"
  refresh_tree Library/Extensions/NVPrimarySelector.kext
fi
put_signed "$OUT/nvk/libvulkan_nouveau.dylib" Library/GPUBundles/nvmtl/libvulkan_nouveau.dylib
# the native Vulkan presentation runtime (tools/nvk-bridge/README.md), its folder whole. Its build step signed its two
# libraries and wrote the frontend's SHA-256 into nvk-bridge-runtime.properties, so they are copied as they are.
NB=Library/GPUBundles/nvmtl/minecraft
drop_lines "$NB"; rm -rf "${R:?}/$NB"
for f in lib/libnvk_minecraft.dylib lib/libnvk_renderer.dylib; do put_file "$OUT/nvkbridge/$f" "$NB/$f" 755; done
for f in nvk_bridge_icd.json nvk-bridge-runtime.properties; do put_file "$OUT/nvkbridge/$f" "$NB/$f"; done
# how an application selects it, at the top of the package beside install.sh (the runtime's README.md stays in the source)
put_file "$HERE/tools/nvk-bridge/INSTALL.md" MINECRAFT-NVK.md
put_file "$HERE/tools/nvk-bridge/APPLICATIONS.md" NVK-APPLICATIONS.md
put_signed "$OUT/xlate/libnvmtl_translate.dylib" Library/GPUBundles/nvmtl/libnvmtl_translate.dylib
# The plugin opens the libnvmtl_translate.dylib beside itself whenever it can read one, and nvmtl/'s only when there is
# none (plugin/NVMTLLibraryLoad.m, nvmtl_xlate_ready). Release 2.9 carries its translator only there, in the bundle, so
# the packages made before this copy was added (from the 3.0 branch, and from 3.0.1 up to b80056ef), which put this
# build's in nvmtl/ alone, translated every Metal shader with 2.9's. The bundle's copy is now this build's too, and
# nvmtl/'s stays (the plugin's fallback, and the copy the card checks and other tools load). A base without the copy in
# the bundle gets none: the plugin then opens nvmtl/'s, which is this build's, and install.sh replaces the installed
# bundle whole, so no older copy is left beside the plugin.
# check_package.sh stops a package whose two copies are not the same build.
XB=Library/GPUBundles/NVMTLDriver.bundle/Contents/MacOS/libnvmtl_translate.dylib
if [ -f "$R/$XB" ]; then put_signed "$OUT/xlate/libnvmtl_translate.dylib" "$XB"; fi
if [ -f "$R/Library/GPUBundles/nvmtl/libnvmtl_osver.dylib" ]; then
  put_signed "$OUT/osver/libnvmtl_osver.dylib" Library/GPUBundles/nvmtl/libnvmtl_osver.dylib
else
  echo "note: the base package has no Library/GPUBundles/nvmtl/libnvmtl_osver.dylib; the one built here is not added"
fi
# the plugin binary goes in before finish_package.sh, whose reseal refreshes it with the bundle's seal
put_file "$OUT/plugin/NVMTLDriver" Library/GPUBundles/NVMTLDriver.bundle/Contents/MacOS/NVMTLDriver 755
# --- native OpenGL (zink component, docs/ZINK-OPENGL.md) ---
# The runtime goes in nvmtl/zink, which install.sh installs, backs up and restores with nvmtl; the GL driver bundle
# beside NVMTLDriver.bundle. Zink opens its Vulkan driver by name (@rpath/libnvk_zink_vulkan.dylib): the nvkbridge
# component's frontend, and beside it the copy of this build's NVK that the frontend loads (libnvk_renderer.dylib).
ZO=$OUT/zink; ZR=Library/GPUBundles/nvmtl/zink
for f in libnvk_zink.dylib libnvk_cgl.dylib zink_sync_probe gld_bundle_probe; do put_signed "$ZO/zink/$f" "$ZR/$f"; done
for f in cgl-dispatch-map.json MESA-SOURCE.json; do put_file "$ZO/zink/$f" "$ZR/$f"; done
[ -f "$OUT/nvkbridge/lib/libnvk_minecraft.dylib" ] && [ -f "$OUT/nvkbridge/lib/libnvk_renderer.dylib" ] ||
  stop "native OpenGL needs the nvkbridge component's frontend and renderer ($OUT/nvkbridge/lib): build nvkbridge"
put_signed "$OUT/nvkbridge/lib/libnvk_minecraft.dylib" "$ZR/libnvk_zink_vulkan.dylib"
put_signed "$OUT/nvkbridge/lib/libnvk_renderer.dylib" "$ZR/libnvk_renderer.dylib"
ZB=Library/GPUBundles/NVKZinkGLDriver.bundle
[ -f "$ZO/NVKZinkGLDriver.bundle/Contents/Info.plist" ] || stop "$ZO/NVKZinkGLDriver.bundle was not built"
drop_lines "$ZB"; rm -rf "${R:?}/$ZB"; mkdir -p "$(dirname "$R/$ZB")"; cp -pR "$ZO/NVKZinkGLDriver.bundle" "$R/$ZB"
codesign --force --sign - "$R/$ZB" >/dev/null 2>&1 || stop "could not sign $ZB"
refresh_tree "$ZB"; echo "replaced $ZB (signed ad hoc)"
# --- end of native OpenGL ---
# --- one package for every release: the kits for macOS 10.7 to 14 (build/legacy, package/pick_kit.sh) ---
# NM_LEGACY_KITS = the folder build/legacy/package_kits.sh wrote (legacy_kits.json and the 13 archives). Each archive is
# checked against the json's SHA-256 and against its own SHA256SUMS, and unpacked to legacy/<release>/; install.sh runs
# the matching one on 10.7 to 14. All 13 or none: a package that silently lacks one release's kit is not made.
put_file "$P/pick_kit.sh" pick_kit.sh 755
if [ -n "${NM_LEGACY_KITS:-}" ]; then
  LK=$(cd "$NM_LEGACY_KITS" && pwd) || stop "NM_LEGACY_KITS=$NM_LEGACY_KITS is not a folder"
  [ -f "$LK/legacy_kits.json" ] || stop "$LK has no legacy_kits.json (build/legacy/package_kits.sh writes it)"
  drop_lines legacy; rm -rf "${R:?}/legacy"; mkdir -p "$R/legacy"
  LT=$PKG/legacy-unpack; rm -rf "$LT"
  for rel in 10.7 10.8 10.9 10.10 10.11 10.12 10.13 10.14 10.15 11 12 13 14; do
    pin=$(python3 -c 'import json,sys; k=json.load(open(sys.argv[1]))["kits"].get(sys.argv[2]) or {}; print(k.get("name",""), k.get("sha256",""))' "$LK/legacy_kits.json" "$rel") \
      || stop "cannot read $LK/legacy_kits.json"
    name=${pin%% *}; want=${pin##* }
    [ -n "$name" ] && [ -n "$want" ] && [ "$name" != "$want" ] || stop "legacy_kits.json has no kit for macOS $rel"
    case "$name" in */*|.*) stop "legacy_kits.json names $name for macOS $rel: not a plain file name";; esac
    [ -f "$LK/$name" ] || stop "the kit for macOS $rel ($LK/$name) is missing"
    got=$(shasum -a 256 "$LK/$name" | cut -d' ' -f1)
    [ "$got" = "$want" ] || stop "$name has SHA-256 $got, not the $want legacy_kits.json pins"
    mkdir -p "$LT/$rel"; tar -xzf "$LK/$name" -C "$LT/$rel" || stop "could not unpack $name"
    top=$(cd "$LT/$rel" && ls); [ "$top" = "${name%.tar.gz}" ] && [ -d "$LT/$rel/$top" ] || stop "$name does not hold the one folder ${name%.tar.gz}"
    K=$LT/$rel/$top
    [ -z "$(find "$K" -type l | sed -n 1p)" ] || stop "the kit for macOS $rel holds a link"
    [ -z "$(find "$K" ! -type f ! -type d | sed -n 1p)" ] || stop "the kit for macOS $rel holds something that is neither a file nor a folder"
    [ "$(tr -cd '0-9.' < "$K/RELEASE" 2>/dev/null)" = "$rel" ] || stop "$name is not the kit for macOS $rel (its RELEASE says otherwise)"
    [ -f "$K/install-legacy.sh" ] && [ -f "$K/kexts/NVRM.kext/Contents/MacOS/NVRM" ] || stop "$name lacks install-legacy.sh or the NVRM kext"
    ( cd "$K" && shasum -a 256 --strict -c SHA256SUMS --quiet ) || stop "$name does not match its own SHA256SUMS"
    mv "$K" "$R/legacy/$rel"; echo "legacy kit for macOS $rel: $name"
  done
  rm -rf "$LT"
  refresh_tree legacy
fi
# --- end of one package for every release ---
if [ -d "$R/licenses" ]; then
  for f in "$HERE"/licenses/*; do if [ -f "$f" ]; then put_file "$f" "licenses/$(basename "$f")"; fi; done
  # This checkout's notice and licence too: install.sh copies licenses/ to /Library/NullMoth/licenses, and the base
  # package's copies describe the base release (they do not name, for example, the PolyForm files of this NVK chain).
  put_file "$HERE/NOTICE" licenses/NOTICE; put_file "$HERE/LICENSE" licenses/LICENSE
  for f in NOTICE LICENSE; do if [ -f "$R/$f" ]; then put_file "$HERE/$f" "$f"; fi; done
fi
if [ -n "${NM_PACKAGE_VERSION:-}" ]; then
  printf '%s\n' "$NM_PACKAGE_VERSION" > "$R/VERSION"; bash "$P/sums_refresh.sh" "$R" VERSION; echo "VERSION $NM_PACKAGE_VERSION"
fi
if [ -n "${NM_BUILD_INFO:-}" ]; then put_file "$NM_BUILD_INFO" NULLMOTH-LOCAL-BUILD.txt; fi

# 4. the release's own last stage
RZ=$OUT/ryzenadj/ryzenadj
[ -f "$RZ" ] || stop "$RZ was not built"
RZSHA=$(shasum -a 256 "$RZ" | cut -d' ' -f1)
bash "$P/finish_package.sh" "$R" --nvencvt "$OUT/nvencvt/libnvencvt.dylib" --air-dis "$OUT/userland/nvmtl-air-dis" \
  --nmsmn "$OUT/kexts/nmsmn/NMSMN.kext" "$RZ" "$RZSHA" --boost "$OUT/boost/nvmtl-boost" --vulkan-loader "$OUT/vulkan-loader"

# 5. what install.sh will check first
( cd "$R" && shasum -a 256 --strict -c SHA256SUMS --quiet ) || stop "SHA256SUMS does not match the staged files"
bash "$R/sums_complete.sh" "$R" || stop "a staged file is not listed in SHA256SUMS"
T=$PKG/${NM_PACKAGE_NAME:-nullmoth-nvidia-local.tar.gz}
# A package is passed on: its headers name root/wheel, not the account and group that built it, and it carries no
# extended attributes, ACLs or file flags of this Mac (com.apple.quarantine names the browser that downloaded the base,
# com.apple.provenance this Mac's records). COPYFILE_DISABLE=1 keeps out the "._name" AppleDouble entries only.
rm -f "$T"; ( cd "$PKG" && COPYFILE_DISABLE=1 tar --uid 0 --gid 0 --uname root --gname wheel --no-xattrs --no-acls --no-fflags \
  --no-mac-metadata -czf "$T" pkgroot ) || stop "could not write $T"
echo "package: $R"
echo "tarball: $T ($(shasum -a 256 "$T" | cut -d' ' -f1))"
