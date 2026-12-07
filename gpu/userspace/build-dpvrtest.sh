#!/bin/bash
# macOS with Xcode: build the iOS check tool. usage: build-dpvrtest.sh [out dir]
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${1:-$HERE/out}
mkdir -p "$OUT"
xcrun --sdk iphoneos clang -arch arm64 -miphoneos-version-min=16.0 -O2 -Wall -Wno-unused-parameter \
	-I"$HERE/compat" -I"$HERE/../port/xnu" "$HERE/dpvr_shim.c" "$HERE/dpvrtest.c" \
	-framework IOKit -o "$OUT/dpvrtest"
codesign -f -s - --entitlements "$HERE/ent.plist" "$OUT/dpvrtest"
echo "$OUT/dpvrtest"
