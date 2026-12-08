#!/bin/bash
# Build the phone agent on a Mac over SSH. usage: MAC_HOST=user@host build.sh <out-file>
set -eu
H=${MAC_HOST:?set MAC_HOST=user@host}; OUT=${1:?output file}
here=$(cd "$(dirname "$0")" && pwd)
ssh "$H" 'mkdir -p ~/dandelion-build/agent'
scp -q "$here/agent.c" "$here/usbmux.c" "$here/../../gpu/userspace/ent.plist" "$H:dandelion-build/agent/"
ssh "$H" 'cd ~/dandelion-build/agent &&
	xcrun --sdk iphoneos clang -arch arm64 -miphoneos-version-min=16.0 -O2 -Wall -Werror -o agent agent.c usbmux.c &&
	codesign -f -s - --entitlements ent.plist agent'
scp -q "$H:dandelion-build/agent/agent" "$OUT"
