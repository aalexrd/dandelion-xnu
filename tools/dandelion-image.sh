#!/usr/bin/env bash
# Wrap a built kernel into a flashable boot image.
#   tools/dandelion-image.sh KERNEL TAG ["extra boot-args"] [ADT] [QUIET]
# ADT is a file name in shim/out/dandelion (default: the XR one, which needs dxr=1).
# Writes shim/out/dandelion/shim-TAG-boot.img. Not safe to run concurrently
# (payload.bin is shared).
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
kernel=$(realpath "${1:?kernel}"); tag=${2:?tag}
daily="cpus=8 sweetfb_noconsole=1 dtouch=1 dwifi=6 dbt=1 dwlan=3 dxr=1"
args=${3-$daily}; adt=${4:-dandelion-wlan-xr.adt}; quiet=${5:-1}
base="debug=0x14e serial=3 -v keepsyms=1 rd=msdcroot0 msdcroot=userdata msdcwrite=1 rootrw=1 unentitled_ios_sim_launch=1 ignition_level=1 launchd_unsecure_cache=1 wdt=-1"
cd "$here"
python3 tools/mkpayload.py "$kernel" "shim/out/dandelion/$adt" shim/out/dandelion/payload.bin --cmdline "$base $args" >/dev/null
(cd shim && QUIET=$quiet BOARD=dandelion STAGE15=1 TAG="$tag" ./build.sh out/dandelion/payload.bin) | grep -m1 sha256
echo "shim/out/dandelion/shim-$tag-boot.img"
