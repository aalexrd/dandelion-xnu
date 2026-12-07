#!/bin/bash
# macOS with Xcode: build the Vulkan check tool.
# usage: build-vktest.sh <dir with vulkan/ and vk_video/ headers (img-pvr include/)> [out dir]
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
INC=${1:?img-pvr include dir}
OUT=${2:-$HERE/out}
mkdir -p "$OUT"
xcrun --sdk iphoneos clang -arch arm64 -miphoneos-version-min=16.0 -O2 -Wall \
	-I"$INC" "$HERE/vktest.c" -o "$OUT/vktest"
codesign -f -s - --entitlements "$HERE/ent.plist" "$OUT/vktest"
echo "$OUT/vktest"
