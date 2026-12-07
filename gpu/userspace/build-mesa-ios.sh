#!/bin/bash
# macOS with Xcode: cross-build img-pvr's Vulkan driver for iOS arm64 against
# dpvr_shim.c. NEVER RUN: expect to fix compile and meson errors on first use.
#
# usage: build-mesa-ios.sh <work dir>
# needs: brew install meson ninja bison flex pkg-config llvm libclc spirv-llvm-translator
#        pip3 install mako packaging pyyaml
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1"
W=$(cd "$1" && pwd)
IMG_PVR_SHA=9e1c0279d6c0a3e6419c5818a82ae6903e0d921c
export PATH="$(brew --prefix bison)/bin:$(brew --prefix flex)/bin:$(brew --prefix llvm)/bin:$PATH"

fetch() {	# dir url ref
	[ -d "$1" ] && return
	git init -q "$1"
	git -C "$1" fetch -q --depth 1 "$2" "$3"
	git -C "$1" checkout -q FETCH_HEAD
}
fetch "$W/img-pvr" https://github.com/JimVulkan/img-pvr "$IMG_PVR_SHA"
# Meson forces the beta extensions on for Darwin, but the fork does not ship their
# header: take the one matching its vulkan_core.h (VK_HEADER_VERSION 363).
beta=$W/img-pvr/include/vulkan/vulkan_beta.h
if [ ! -f "$beta" ]; then
	curl -fsSL -o "$beta" https://raw.githubusercontent.com/KhronosGroup/Vulkan-Headers/v1.4.363/include/vulkan/vulkan_beta.h
	echo "bb43577a445c357c3f0c03572b3dd3ebd9fca39914c0092f7d77e942af05d3fc  $beta" | shasum -a 256 -c -
fi
# The common Vulkan image object only keeps the DRM format modifier on Linux and
# BSD; the PowerVR driver reads it everywhere. (Outside src/imagination.)
sed -i.orig 's/^#if DETECT_OS_LINUX || DETECT_OS_BSD$/#if DETECT_OS_LINUX || DETECT_OS_BSD || DETECT_OS_APPLE/' \
	"$W/img-pvr/src/vulkan/runtime/vk_image.h" "$W/img-pvr/src/vulkan/runtime/vk_image.c"
# A Mach-O UUID is 16 bytes and the PowerVR driver wants a 20-byte build id.
# (Outside src/imagination.)
sed -i.orig 's/return sizeof(note->uuid_cmd.uuid);/return 20;/' "$W/img-pvr/src/util/build_id.c"
grep -q 'return 20;' "$W/img-pvr/src/util/build_id.c"
# The driver takes its device page size from the OS. iOS reports 16 KiB, the GPU
# heaps of our kernel are 4 KiB, and the mismatch maps a quarter of each buffer.
# (Outside src/imagination.)
sed -i.orig 's/const long page_size = sysconf(_SC_PAGESIZE);/const long page_size = 4096;/' \
	"$W/img-pvr/src/util/os_misc.c"
grep -q 'const long page_size = 4096;' "$W/img-pvr/src/util/os_misc.c"
# headers only: Mesa does not use libdrm on Darwin, the shim provides the calls
fetch "$W/libdrm" https://gitlab.freedesktop.org/mesa/drm.git refs/tags/libdrm-2.4.133

SDK=$(xcrun --sdk iphoneos --show-sdk-path)
CC=$(xcrun --sdk iphoneos -find clang)
FLAGS="-arch arm64 -isysroot $SDK -miphoneos-version-min=16.0"

mkdir -p "$W/shim"
for f in dpvr_shim dpvr_interpose; do
	"$CC" $FLAGS -O2 -fvisibility=hidden -I"$HERE/compat" -I"$HERE/../port/xnu" \
		-c "$HERE/$f.c" -o "$W/shim/$f.o"
done
rm -f "$W/shim/libdpvr.a"
xcrun ar rcs "$W/shim/libdpvr.a" "$W/shim/dpvr_shim.o" "$W/shim/dpvr_interpose.o"

# host tools that compile the driver's built-in shaders
cd "$W/img-pvr"
[ -f build-host/build.ninja ] || meson setup build-host -Dbuildtype=release \
	-Dmesa-clc=enabled -Dprecomp-compiler=enabled -Dvulkan-drivers=imagination \
	-Dgallium-drivers= -Dplatforms= -Dllvm=enabled -Dopengl=false -Degl=disabled \
	-Dglx=disabled -Dgbm=disabled -Dtools= -Dvideo-codecs=
ninja -C build-host src/compiler/clc/mesa_clc src/compiler/spirv/vtn_bindgen2 \
	src/imagination/pco/uscgen/pco_clc src/imagination/pdsc/pdsc_precomp
mkdir -p build-host/bin
cp build-host/src/compiler/clc/mesa_clc build-host/src/compiler/spirv/vtn_bindgen2 \
	build-host/src/imagination/pco/uscgen/pco_clc \
	build-host/src/imagination/pdsc/pdsc_precomp build-host/bin/
export PATH="$PWD/build-host/bin:$PATH"

list() {	# meson array of words
	local out="" w
	for w in "$@"; do out="$out'$w',"; done
	echo "[${out%,}]"
}
CARGS="$FLAGS -I$HERE/compat -I$W/libdrm -I$W/libdrm/include/drm"
LARGS="$FLAGS -Wl,-force_load,$W/shim/libdpvr.a -framework IOKit"
cat > "$W/ios.ini" <<INI
[binaries]
c = '$CC'
cpp = '$CC++'
objc = '$CC'
objcpp = '$CC++'
ar = '$(xcrun --sdk iphoneos -find ar)'
strip = '$(xcrun --sdk iphoneos -find strip)'
pkg-config = 'pkg-config'

[built-in options]
c_args = $(list $CARGS)
cpp_args = $(list $CARGS)
objc_args = $(list $CARGS)
objcpp_args = $(list $CARGS)
c_link_args = $(list $LARGS)
cpp_link_args = $(list $LARGS)
objc_link_args = $(list $LARGS)
objcpp_link_args = $(list $LARGS)

[properties]
pkg_config_libdir = ['$W/pkgconfig-empty']
needs_exe_wrapper = true

[host_machine]
system = 'darwin'
cpu_family = 'aarch64'
cpu = 'aarch64'
endian = 'little'
INI
mkdir -p "$W/pkgconfig-empty"
[ -f build-ios/build.ninja ] || meson setup build-ios --cross-file "$W/ios.ini" \
	-Dbuildtype=debugoptimized -Db_ndebug=true -Dplatforms= -Dgallium-drivers= \
	-Dvulkan-drivers=imagination -Dimagination-srv=true -Dmesa-clc=system \
	-Dprecomp-compiler=system -Dllvm=disabled -Dzstd=disabled -Dglx=disabled \
	-Degl=disabled -Dgbm=disabled -Dopengl=false -Dgles1=disabled -Dgles2=disabled \
	-Dvulkan-layers= -Dtools= -Dperfetto=false -Dlibunwind=disabled
# Mesa leaves unimplemented Vulkan entrypoints as undefined weak symbols (NULL on
# ELF); ld64 needs them looked up at load time. Only for this link, so that meson's
# configure checks still see missing functions.
lib=src/imagination/vulkan/libvulkan_powervr_mesa.dylib
sed -i '' "/^build ${lib//\//\\/}:/,/^\$/ s/^ LINK_ARGS = /&-Wl,-undefined,dynamic_lookup /" build-ios/build.ninja
grep -q 'dynamic_lookup' build-ios/build.ninja
ninja -C build-ios $lib
# a strong symbol looked up at load time would stop the library from loading
if xcrun nm -m "build-ios/$lib" | grep 'dynamically looked up' | grep -v ' weak '; then
	echo "unresolved symbols above"; exit 1
fi
