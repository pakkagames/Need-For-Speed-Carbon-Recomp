#!/bin/sh
# Applies this project's changes to the XenonRecomp submodule. Safe to run more than once.
# Run from the repo root before building the tools:  sh scripts/apply_patches.sh
set -e
cd "$(dirname "$0")/../tools/XenonRecomp"
for p in ../../patches/xenonrecomp-*.patch; do
    if git apply --reverse --check "$p" 2>/dev/null; then
        echo "already applied: $p"
    else
        git apply "$p"
        echo "applied: $p"
    fi
done
