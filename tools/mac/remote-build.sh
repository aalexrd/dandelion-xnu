#!/bin/bash
# Runs on the Mac: builds the dandelion kernel from ~/dandelion-build/patches.
set -eo pipefail
D=$HOME/dandelion-build
export PATH=$D/bin:$PATH:/opt/homebrew/bin
export MACOS_VERSION=13.5 KERNEL_CONFIG=DEVELOPMENT MACHINE_CONFIG=DANDELION
export KDKROOT=$D/kdk/expanded/KDK.pkg/Payload
export CCACHE=ccache CCACHE_DIR=$D/ccache CCACHE_COMPRESS=1 CCACHE_MAXSIZE=5G
export MAKEFLAGS=-k
cd "$D/dxb"
git checkout -q -- . && git clean -qfd patches
cp "$D"/patches/*.patch "$D"/patches/*.sh patches/
cp "$D"/9999-mac-iig.sh patches/
# start from the pristine source every time; ccache keeps recompiles cheap
if [ -d xnu ]; then git -C xnu reset -q --hard && git -C xnu clean -qfdx; fi
rm -rf build/xnu.obj build/xnu.sym
python3 - <<'PY'
from pathlib import Path
p = Path('build.sh'); t = p.read_text()
old = 'ARCHS="x86_64 arm64e" VALID_ARCHS="x86_64 arm64e"'
assert t.count(old) == 1
p.write_text(t.replace(old, 'ARCHS="arm64" VALID_ARCHS="arm64" '
    "OTHER_CFLAGS='$(inherited) -mcpu=cortex-a53 -mno-outline-atomics'"))
PY
start=$(date +%s)
rc=0; bash build.sh > "$D/build.log" 2>&1 || rc=$?
echo "build.sh exit $rc after $(( $(date +%s) - start )) s"
ls -l build/xnu.obj/kernel.development.dandelion 2>/dev/null || true
# as in CI: none of our own patches may be skipped
if grep -aE 'Skipping patch .*/0[0-9]{3}-' "$D/build.log"; then echo "own patches skipped"; exit 1; fi
exit $rc
