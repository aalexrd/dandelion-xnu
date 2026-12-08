#!/bin/bash
# macOS with Xcode: OpenGL ES for iOS arm64 as Mesa's Zink behind the off-screen
# interface (libOSMesa), drawing through our PowerVR Vulkan driver.
#
# usage: build-zink-ios.sh <work dir>
# needs: ninja, brew bison (macOS's 2.3 is too old), python3. meson and its
# modules go into a venv inside the work dir. The cross build follows
# Yousef13710/IOS-for-Merlinx tools/mk-mesa.sh (MIT).
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1"
W=$(cd "$1" && pwd)
VERSION=25.0.7	# the last series with OSMesa
SHA256=592272df3cf01e85e7db300c449df5061092574d099da275d19e97ef0510f8a6
export PATH="$(brew --prefix bison)/bin:$W/venv/bin:$PATH"
cd "$W"

if [ ! -x venv/bin/meson ]; then
	python3 -m venv venv
	venv/bin/pip -q install meson mako pyyaml packaging
fi
[ -f mesa-$VERSION.tar.xz ] || curl -fsSL -o mesa-$VERSION.tar.xz https://archive.mesa3d.org/mesa-$VERSION.tar.xz
echo "$SHA256  mesa-$VERSION.tar.xz" | shasum -a 256 -c -

# unpacked and patched again whenever the patches change
stamp=$(cat "$HERE"/*.patch "$0" | shasum -a 256 | cut -d' ' -f1)
if [ "$(cat mesa-$VERSION/.stamp 2>/dev/null)" != "$stamp" ]; then
	rm -rf mesa-$VERSION build
	tar xJf mesa-$VERSION.tar.xz
	for p in "$HERE"/*.patch; do patch -s -d mesa-$VERSION -p1 < "$p"; done
	echo "$stamp" > mesa-$VERSION/.stamp
fi

CC=$(xcrun --sdk iphoneos -find clang)
SDK=$(xcrun --sdk iphoneos --show-sdk-path)
T="'-arch', 'arm64', '-isysroot', '$SDK', '-miphoneos-version-min=16.0'"
cat > cross.ini <<INI
[binaries]
c = ['$CC', $T]
cpp = ['$CC++', $T]
objc = ['$CC', $T]
ar = '$(xcrun --sdk iphoneos -find ar)'
strip = '$(xcrun --sdk iphoneos -find strip)'
pkg-config = 'false'

[host_machine]
system = 'darwin'
subsystem = 'ios'
cpu_family = 'aarch64'
cpu = 'aarch64'
endian = 'little'

[properties]
needs_exe_wrapper = true
INI

# softpipe is what OSMesa links against; GALLIUM_DRIVER=zink selects Zink
[ -f build/build.ninja ] || meson setup build mesa-$VERSION --cross-file cross.ini --wrap-mode=nofallback \
	--buildtype=release -Db_ndebug=true -Dplatforms= -Dgallium-drivers=softpipe,zink -Dvulkan-drivers= \
	-Dglx=disabled -Degl=disabled -Dgbm=disabled -Dosmesa=true -Dllvm=disabled -Dshared-glapi=enabled \
	-Dgles1=disabled -Dgles2=enabled -Dopengl=true -Dzstd=disabled -Dxmlconfig=disabled -Dexpat=disabled \
	-Dshader-cache=enabled -Dvalgrind=disabled -Dlibunwind=disabled -Dglvnd=disabled -Dvideo-codecs= \
	-Dtools= -Dgallium-vdpau=disabled -Dgallium-va=disabled -Dgallium-xa=disabled -Dlmsensors=disabled \
	-Dbuild-tests=false
ninja -C build

mkdir -p out
cp build/src/gallium/targets/osmesa/libOSMesa.8.dylib out/
install_name_tool -id @rpath/libOSMesa.8.dylib out/libOSMesa.8.dylib
xcrun strip -x out/libOSMesa.8.dylib
codesign -f -s - out/libOSMesa.8.dylib
xcrun clang -arch arm64 -isysroot "$SDK" -miphoneos-version-min=16.0 -O2 -Wall \
	-Imesa-$VERSION/include "$HERE/glestest.c" out/libOSMesa.8.dylib \
	-Wl,-rpath,@executable_path -Wl,-rpath,/private/var/tmp -o out/glestest
codesign -f -s - --entitlements "$HERE/ent.plist" out/glestest
ls -l out
