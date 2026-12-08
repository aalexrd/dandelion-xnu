#!/usr/bin/env bash
# Apply the Dandelion edits to the iOS root image and convert it for fastboot.
#
#   tools/dandelion-update-root.sh           update ios-root.img and ios-root.simg
#   tools/dandelion-update-root.sh --flash   ... then flash userdata (phone in fastboot)
#
# Run as your own user; it asks for sudo only to mount, patch and unmount.
# Flashing userdata resets the phone's data AND erases the saved boot logs:
# read any log you need first.
set -euo pipefail

flash=0
case "${1:-}" in
	"") ;;
	--flash) flash=1 ;;
	*) echo "usage: $0 [--flash]" >&2; exit 2 ;;
esac

if [[ $EUID -eq 0 ]]; then
	echo "run this without sudo; it calls sudo itself" >&2
	exit 1
fi

tools=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
project=$(cd "$tools/../.." && pwd)
img=$project/ios-root/ios-root.img
simg=$project/ios-root/ios-root.simg
fw=$project/backup/firmware
mnt=/mnt/iosroot

# everything the patch copies, checked before anything is mounted
missing=0
for f in "$img" \
	"$fw/novatek_ts_hlt_fw.bin" \
	"$fw/WIFI_RAM_CODE_soc1_0_1_1.bin" \
	"$fw/soc1_0_patch_mcu_1_1_hdr.bin" \
	"$fw/soc1_0_ram_bt_1_1_hdr.bin" \
	"$fw/soc1_0_ram_mcu_1_1_hdr.bin" \
	"$fw/soc1_0_ram_wifi_1_1_hdr.bin" \
	"$fw/rgx.fw" "$fw/rgx.sh" "$fw/rgx.fw.22.87.104.18" \
	"$fw/libdandelionbt.dylib" \
	"$fw/gl/libOSMesa.8.dylib" "$fw/gl/libvulkan_powervr_mesa.dylib" \
	"$fw/gl/libdandelion-gl.dylib"; do
	if [[ ! -f $f ]]; then
		echo "missing: $f" >&2
		missing=1
	fi
done
[[ $missing -eq 0 ]] || exit 1

if mountpoint -q "$mnt"; then
	echo "$mnt is already mounted; unmount it first: sudo umount $mnt" >&2
	exit 1
fi

sudo mkdir -p "$mnt"
sudo mount -t hfsplus -o loop,force,rw "$img" "$mnt"
trap 'mountpoint -q "$mnt" && sudo umount "$mnt"' EXIT
# hfsplus falls back to read-only on a volume it distrusts
if findmnt -no OPTIONS "$mnt" | grep -qE '(^|,)ro(,|$)'; then
	echo "$mnt mounted read-only; nothing changed" >&2
	exit 1
fi
sudo python3 -I "$tools/dandelion-root-patch.py" "$mnt"
sudo umount "$mnt"
trap - EXIT

echo "converting to $simg ..."
python3 -I "$tools/img2simg.py" "$img" "$simg"
echo "root image ready"

if [[ $flash -eq 0 ]]; then
	echo "to flash it: $0 --flash   (or: fastboot flash userdata $simg)"
	exit 0
fi

# the one phone in fastboot, or the one named by ANDROID_SERIAL
mapfile -t found < <(fastboot devices | awk 'NF {print $1}')
serial=${ANDROID_SERIAL:-}
if [[ -z $serial && ${#found[@]} -eq 1 ]]; then
	serial=${found[0]}
fi
if [[ -z $serial ]] || ! printf '%s\n' "${found[@]}" | grep -qxF -- "$serial"; then
	echo "need exactly one phone in fastboot (or set ANDROID_SERIAL); image is ready but not flashed" >&2
	exit 1
fi
read -r -p "Flash userdata? This erases the phone's data and saved logs [y/N] " answer
[[ $answer == [yY] ]] || { echo "not flashed"; exit 0; }
fastboot -s "$serial" flash userdata "$simg"
echo "userdata flashed; the phone stays in fastboot"
