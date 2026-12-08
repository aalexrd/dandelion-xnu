#!/bin/bash
# macOS with Xcode, after build-zink-ios.sh in the same work dir: the OpenGL ES
# layer for backboardd (kernel boot-arg dgl=1) and its off-screen test.
#
# usage: build-eagl.sh <work dir>
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
W=$(cd "$1" && pwd)
REF=https://github.com/Yousef13710/IOS-for-Merlinx	# MIT
REF_SHA=efd7f1b
cd "$W"
[ -d merlinx ] || git clone -q "$REF" merlinx
git -C merlinx checkout -qf "$REF_SHA"
git -C merlinx apply "$HERE/eagl-pitch.diff"
R=$W/merlinx/userland
SDK=$(xcrun --sdk iphoneos --show-sdk-path)
CC=(xcrun --sdk iphoneos clang -arch arm64 -isysroot "$SDK" -miphoneos-version-min=16.0 -O2)
GL=/private/var/dandelion-gl

mkdir -p out obj
cp out/libOSMesa.8.dylib obj/libOSMesa.8.dylib
install_name_tool -id $GL/libOSMesa.8.dylib obj/libOSMesa.8.dylib
codesign -f -s - obj/libOSMesa.8.dylib
nm -gU obj/libOSMesa.8.dylib | awk '$3 ~ /^_gl/ { print substr($3, 2) }' > obj/exported-gl.txt
"$R/mkeagl.py" "$R/src/eagl_slots.txt" mesa-25.0.7/src/mapi/glapi/registry/gl.xml obj/exported-gl.txt "$R/src/eagl.c" > obj/eagl_gen.h
# the layer reads its switches with sysctlbyname("kern.bootargs"): see gl_dandelion.c
"${CC[@]}" -c -Iobj -I"$R/src" -Dsysctlbyname=dandelion_sysctlbyname "$R/src/eagl.c" -o obj/eagl.o
"${CC[@]}" -dynamiclib -install_name $GL/libdandelion-gl.dylib -Iobj -I"$R/src" \
	"$HERE/gl_dandelion.c" obj/eagl.o obj/libOSMesa.8.dylib \
	-framework CoreFoundation -framework IOKit -framework IOSurface -lobjc -o obj/libdandelion-gl.dylib
codesign -f -s - obj/libdandelion-gl.dylib
"${CC[@]}" -Wall "$HERE/eagltest.c" -framework CoreFoundation -framework IOSurface -lobjc -o obj/eagltest
codesign -f -s - --entitlements "$HERE/ent.plist" obj/eagltest
ls -l obj
