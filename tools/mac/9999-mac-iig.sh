#!/bin/bash
# Mac only (not in the repo patch set): see iig-cached.
sed -i '' 's|export IIG := .*|export IIG := $(HOME)/dandelion-build/bin/iig-cached|' makedefs/MakeInc.cmd
grep -q iig-cached makedefs/MakeInc.cmd
