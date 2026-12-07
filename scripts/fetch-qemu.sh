#!/bin/sh
# SPDX-License-Identifier: MIT
#
# Makes <dir> a checkout of the QEMU commit pinned in qemu.lock.
#
# QEMU is fetched instead of being a git submodule because this repository
# uses SHA-256 object IDs and QEMU uses SHA-1; git can't mix the two.
# The checkout is forced to the pinned commit, which also drops the glue patch;
# the build reapplies it.
#
# Usage: fetch-qemu.sh <lock-file> <dir>

set -eu

lock=$1
dir=$2

QEMU_URL=$(sed -n 's/^QEMU_URL=//p' "$lock")
QEMU_TAG=$(sed -n 's/^QEMU_TAG=//p' "$lock")
QEMU_COMMIT=$(sed -n 's/^QEMU_COMMIT=//p' "$lock")

if [ -z "$QEMU_URL" ] || [ -z "$QEMU_TAG" ] || [ -z "$QEMU_COMMIT" ]; then
    echo "fetch-qemu: $lock must set QEMU_URL, QEMU_TAG and QEMU_COMMIT" >&2
    exit 1
fi

# Stops if the tag no longer names the pinned commit: a moved tag must not change what we build.
verify_tag()
{
    tagged=$(git -C "$dir" rev-parse "$QEMU_TAG^{commit}")

    if [ "$tagged" != "$QEMU_COMMIT" ]; then
        echo "fetch-qemu: tag $QEMU_TAG is $tagged, but qemu.lock pins $QEMU_COMMIT" >&2
        exit 1
    fi
}

if [ ! -d "$dir/.git" ]; then
    git clone --depth 1 --branch "$QEMU_TAG" "$QEMU_URL" "$dir"
fi

if [ "$(git -C "$dir" rev-parse HEAD)" != "$QEMU_COMMIT" ]; then
    git -C "$dir" fetch --depth 1 origin tag "$QEMU_TAG"
    verify_tag
    git -C "$dir" checkout --force --detach "$QEMU_COMMIT"
fi

verify_tag
echo "fetch-qemu: $dir is QEMU $QEMU_TAG ($QEMU_COMMIT)"
