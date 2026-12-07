#!/bin/bash
# Build the dandelion kernel on a Mac over SSH and fetch it.
# usage: MAC_HOST=user@host tools/mac/build.sh <output-dir>
#
# One-time setup on the Mac, in ~/dandelion-build: dxb/ (darwin-xnu-build at the
# DXB_SHA of .github/workflows/xnu.yml), the 13.5 Kernel Debug Kit expanded into
# kdk/expanded (pkgutil --expand-full, no root needed), bin/xcodes (a stub that
# exits 0) and iigcache/ (the iig-generated files of a CI xnu-buildtree artifact,
# plus inputs.sha256 of the .iig sources).
set -eu
H=${MAC_HOST:?set MAC_HOST=user@host}; OUT=${1:?output directory}
here=$(cd "$(dirname "$0")" && pwd)
rsync -a --delete "$here/../../xnu/patches/" "$H:dandelion-build/patches/"
scp -q "$here/remote-build.sh" "$here/9999-mac-iig.sh" "$H:dandelion-build/"
scp -q "$here/iig-cached" "$H:dandelion-build/bin/"
ssh -o ServerAliveInterval=30 "$H" 'chmod +x ~/dandelion-build/bin/iig-cached && caffeinate -i bash ~/dandelion-build/remote-build.sh'
mkdir -p "$OUT"
scp -q "$H:dandelion-build/dxb/build/xnu.obj/DEVELOPMENT_ARM64_DANDELION/kernel.development.dandelion" "$OUT/"
