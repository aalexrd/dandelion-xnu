#!/bin/bash
# PowerVR DDK 1.11@5425693 services source (dual MIT/GPLv2) for the Redmi 10A GPU,
# from Xiaomi's published kernel. Staged untracked; 0151 adds the XNU port and the
# make rule that builds it (build.sh runs the .sh files before the .patch files).
set -euo pipefail
[[ "${MACHINE_CONFIG:-}" == DANDELION ]] || exit 0
[[ -f config/MasterVersion ]] || exit 1

ddk_sha=8974b9164af90d94603900b229264ae879a83a83
ddk_dir=drivers/misc/mediatek/gpu/gpu_rgx/m1.11ED5425693

# the patch step can run again over an already prepared tree
if grep -qs '1\.11@5425693' dandelion_ddk/src/include/pvrversion.h; then
	exit 0
fi
ddk_tmp=$(mktemp -d)
trap 'rm -rf "$ddk_tmp"' EXIT

git init -q "$ddk_tmp"
git -C "$ddk_tmp" remote add origin https://github.com/MiCode/Xiaomi_Kernel_OpenSource
git -C "$ddk_tmp" sparse-checkout set "$ddk_dir"
git -C "$ddk_tmp" fetch -q --depth 1 --filter=blob:none origin "$ddk_sha"
git -C "$ddk_tmp" checkout -q FETCH_HEAD
[[ "$(git -C "$ddk_tmp" rev-parse HEAD)" == "$ddk_sha" ]]
grep -q '1\.11@5425693' "$ddk_tmp/$ddk_dir/include/pvrversion.h"

rm -rf dandelion_ddk/src
mkdir -p dandelion_ddk
cp -R "$ddk_tmp/$ddk_dir" dandelion_ddk/src
echo "Staged PowerVR DDK 1.11@5425693 ($ddk_sha) for DANDELION"
