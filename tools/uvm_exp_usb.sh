#!/bin/bash
# tools/uvm_exp_usb.sh: a separate, removable OpenCore for the UVM test boot.
#
#   sudo bash tools/uvm_exp_usb.sh <kexts dir> <USB disk, e.g. disk4> [<internal OpenCore partition, default disk1s1>]
#
# <kexts dir> holds NVRMUVMExp.kext (build_nvrm.sh with NVRM_TEST_ID=com.nullmoth.NVRM.uvmexp) and NVGUVM.kext, and
# SHA256SUMS for both executables; nothing else is copied.
#
# What it does:
#   1. Mounts the internal OpenCore partition READ-ONLY and checks it: EFI/OC/OpenCore.efi, EFI/BOOT/BOOTx64.efi,
#      config.plist for this Mac's model, Vault Optional, and no NVRM/NVGUVM already injected. It records the sha256 of
#      every file there and checks them again at the end: the normal boot is not changed.
#   2. Erases the USB stick (only a whole external USB disk; you type its name to confirm) as one FAT32 partition and
#      copies that EFI folder onto it.
#   3. On the STICK only: adds the two kexts to EFI/OC/Kexts and to Kernel > Add, and sets Misc > Boot > LauncherOption
#      to Disabled so this OpenCore never adds itself to the firmware's boot order. boot-args, SIP, SMBIOS and every
#      other setting stay exactly as in the normal config.
#
# Nothing is written to the internal disk: not its EFI, not /Library/Extensions, not the kernel collections.
# The way back is to start without the stick (or pick the internal disk in the firmware's boot menu).
set -u
PATH=/usr/bin:/bin:/usr/sbin:/sbin
die() { echo "STOP: $*" >&2; exit 1; }
[ "$(id -u)" = 0 ] || die "run with sudo"
K=${1:?kexts dir}; USB=${2:?USB disk (diskN)}; SRC=${3:-disk1s1}
PB=/usr/libexec/PlistBuddy

# --- the kexts -------------------------------------------------------------------------------------------------------
for b in NVRMUVMExp NVGUVM; do [ -d "$K/$b.kext/Contents/MacOS" ] || die "$K/$b.kext missing"; done
[ -f "$K/SHA256SUMS" ] || die "$K/SHA256SUMS missing"
(cd "$K" && shasum -a 256 -c SHA256SUMS) || die "kext checksums do not match SHA256SUMS"
id=$($PB -c "Print :CFBundleIdentifier" "$K/NVRMUVMExp.kext/Contents/Info.plist")
[ "$id" = com.nullmoth.NVRM.uvmexp ] || die "NVRMUVMExp.kext is $id, not the test build"
[ "$($PB -c "Print :IOKitPersonalities:NVRM:IOProbeScore" "$K/NVRMUVMExp.kext/Contents/Info.plist")" = 2000 ] \
  || die "NVRMUVMExp.kext does not probe above the installed NVRM"

# --- the USB stick: a whole, external USB disk, and not the one macOS or OpenCore start from ---------------------------
case "$USB" in disk[0-9]|disk[0-9][0-9]) ;; *) die "give the whole disk (diskN), not $USB";; esac
info=$(diskutil info "$USB") || die "no $USB"
field() { echo "$info" | sed -n "s|^ *$1: *||p" | head -1; }
[ "$(field 'Protocol')" = USB ] || die "$USB is not a USB disk ($(field 'Protocol'))"
[ "$(field 'Device Location')" = External ] || die "$USB is not external"
case "$(field 'Whole')" in Yes) ;; *) die "$USB is not a whole disk";; esac
src_disk=$(echo "$SRC" | sed 's/s[0-9]*$//')
root_disk=$(diskutil info / | sed -n 's/^ *APFS Physical Store: *//p' | sed 's/s[0-9]*$//')
[ "$USB" != "$src_disk" ] && [ "$USB" != "$root_disk" ] || die "$USB holds macOS or the internal OpenCore"
bytes=$(echo "$info" | sed -n 's/^ *Disk Size: .*(\([0-9]*\) Bytes).*/\1/p' | head -1)
[ -n "$bytes" ] && [ "$bytes" -le 549755813888 ] || die "$USB is larger than 512 GB; use a USB stick"

# --- the internal OpenCore, read-only ------------------------------------------------------------------------------
mnt_src=$(mktemp -d /tmp/uvmexp-src.XXXX)
mount -t msdos -o rdonly "/dev/$SRC" "$mnt_src" || die "cannot mount /dev/$SRC read-only"
trap 'umount "$mnt_src" 2>/dev/null; rmdir "$mnt_src" 2>/dev/null' EXIT
E=$mnt_src/EFI; C=$E/OC/config.plist
[ -f "$E/OC/OpenCore.efi" ] && [ -f "$C" ] || die "no OpenCore at $SRC (EFI/OC)"
[ -f "$E/BOOT/BOOTx64.efi" ] || die "no EFI/BOOT/BOOTx64.efi at $SRC: the stick would not start"
model=$(sysctl -n hw.model)
[ "$($PB -c "Print :PlatformInfo:Generic:SystemProductName" "$C" 2>/dev/null)" = "$model" ] \
  || die "the config at $SRC is not for this Mac ($model)"
vault=$($PB -c "Print :Misc:Security:Vault" "$C" 2>/dev/null)
[ "$vault" = Optional ] || die "Vault is '$vault': a changed config.plist would not start; not supported here"
if $PB -c "Print :Kernel:Add" "$C" | grep -E 'BundlePath = .*(NVRM|NVGUVM|NVAccel)' ; then
  die "the normal config already injects a NullMoth kext; not touching this setup"
fi
before=$(cd "$mnt_src" && find EFI -type f -print0 | sort -z | xargs -0 shasum -a 256 | shasum -a 256)

# --- erase the stick, copy, change the stick's config ------------------------------------------------------------------
echo "The USB disk $USB ($(field 'Device / Media Name'), $(field 'Disk Size' | cut -d'(' -f1)) will be ERASED."
printf 'Type %s to continue: ' "$USB"; read -r answer
[ "$answer" = "$USB" ] || die "not confirmed; nothing changed"
# Whatever the stick holds (an older OpenCore stick, for example) is copied out first, every partition that mounts,
# to <kexts dir>/../stick-backup-<date>/<partition>: put it back with ditto after the test.
BK=$(cd "$K/.." && pwd)/stick-backup-$(date +%Y%m%d-%H%M%S)
for part in $(diskutil list "$USB" | awk '/^ +[0-9]+:/{print $NF}' | grep "^${USB}s"); do
  m=$(mktemp -d /tmp/uvmexp-old.XXXX)
  if mount -t msdos -o rdonly "/dev/$part" "$m" 2>/dev/null; then
    mkdir -p "$BK/$part" && ditto "$m" "$BK/$part" || { umount "$m"; die "could not back up $part; nothing erased"; }
    umount "$m"; echo "backed up $part to $BK/$part"
  fi
  rmdir "$m" 2>/dev/null
done
diskutil unmountDisk "$USB" >/dev/null 2>&1
diskutil eraseDisk FAT32 NVUVMEXP MBRFormat "$USB" || die "erase failed"
DST=/Volumes/NVUVMEXP
[ -d "$DST" ] || die "the stick did not mount at $DST"
ditto "$E" "$DST/EFI" || die "copy failed"
D=$DST/EFI/OC/config.plist
cp -R "$K/NVRMUVMExp.kext" "$K/NVGUVM.kext" "$DST/EFI/OC/Kexts/" || die "kext copy failed"
n=$($PB -c "Print :Kernel:Add" "$D" | grep -c 'BundlePath = ')
add() { # bundle executable comment
  $PB -c "Add :Kernel:Add:$n dict" -c "Add :Kernel:Add:$n:Arch string x86_64" -c "Add :Kernel:Add:$n:BundlePath string $1" \
      -c "Add :Kernel:Add:$n:Comment string $3" -c "Add :Kernel:Add:$n:Enabled bool true" \
      -c "Add :Kernel:Add:$n:ExecutablePath string Contents/MacOS/$2" -c "Add :Kernel:Add:$n:MaxKernel string" \
      -c "Add :Kernel:Add:$n:MinKernel string" -c "Add :Kernel:Add:$n:PlistPath string Contents/Info.plist" "$D" \
    || die "Kernel > Add $1 failed"
  n=$((n + 1))
}
add NVRMUVMExp.kext NVRM "UVM test: NVRM with the nvUvmOps table and patch 621"
add NVGUVM.kext NVGUVM "UVM test: /dev/nvidia-uvm (U1)"
if $PB -c "Print :Misc:Boot:LauncherOption" "$D" >/dev/null 2>&1; then $PB -c "Set :Misc:Boot:LauncherOption Disabled" "$D"
else $PB -c "Add :Misc:Boot:LauncherOption string Disabled" "$D"; fi
plutil -lint "$D" || die "the stick's config.plist does not parse"

after=$(cd "$mnt_src" && find EFI -type f -print0 | sort -z | xargs -0 shasum -a 256 | shasum -a 256)
[ "$before" = "$after" ] || die "the internal OpenCore changed while this ran (it was mounted read-only)"
echo "Differences between the normal config and the stick's:"
diff <(plutil -convert xml1 -o - "$C") <(plutil -convert xml1 -o - "$D")
sync; diskutil eject "$USB" >/dev/null && echo "Stick ready and ejected. Internal OpenCore unchanged (sha256 of all files $before)."
