#!/bin/sh
# SPDX-License-Identifier: MIT
#
# Makes <dir> a checkout of the git source pinned in a lock file as
# <PREFIX>_URL, <PREFIX>_TAG and <PREFIX>_COMMIT.
#
# Sources are fetched instead of being git submodules because this repository
# uses SHA-256 object IDs and the upstreams use SHA-1; git can't mix the two.
# The checkout is forced to the pinned commit, which drops local changes such
# as the QEMU glue patch; the build reapplies it.
#
# Usage: fetch-git.sh <lock-file> <PREFIX> <dir>

set -eu

lock=$1
prefix=$2
dir=$3

# Prints the value of one key from the lock file.
lock_value()
{
    sed -n "s/^${prefix}_$1=//p" "$lock"
}

url=$(lock_value URL)
tag=$(lock_value TAG)
commit=$(lock_value COMMIT)

if [ -z "$url" ] || [ -z "$tag" ] || [ -z "$commit" ]; then
    echo "fetch-git: $lock must set ${prefix}_URL, ${prefix}_TAG and ${prefix}_COMMIT" >&2
    exit 1
fi

# Stops if the tag no longer names the pinned commit: a moved tag must not change what we build.
verify_tag()
{
    tagged=$(git -C "$dir" rev-parse "$tag^{commit}")

    if [ "$tagged" != "$commit" ]; then
        echo "fetch-git: $prefix tag $tag is $tagged, but $lock pins $commit" >&2
        exit 1
    fi
}

if [ ! -d "$dir/.git" ]; then
    git clone --depth 1 --branch "$tag" "$url" "$dir"
fi

if [ "$(git -C "$dir" rev-parse HEAD)" != "$commit" ]; then
    git -C "$dir" fetch --depth 1 origin tag "$tag"
    verify_tag
    git -C "$dir" checkout --force --detach "$commit"
fi

verify_tag
echo "fetch-git: $dir is $prefix $tag ($commit)"
