#!/bin/sh
# SPDX-License-Identifier: MIT
#
# Builds the test guest for am64x-bare: a mainline Linux kernel Image, a
# busybox initramfs and the am64x-bare devicetree blob.
#
# Usage: build-guest.sh <output-dir>
# Versions and checksums are the pinned reference versions from doc/spec.md.

set -eu

LINUX_VERSION=7.3.8
LINUX_SHA256=92e118f37ec9971bb20f91144cc5907fac4af7899f60109681ce2462e0e22eec
BUSYBOX_VERSION=1.37.0
BUSYBOX_SHA256=3311dff32e746499f4df0d5df04d7eb396382d7e108bb9250e7b519b837043a4
CROSS_COMPILE=aarch64-linux-gnu-
export CROSS_COMPILE

out=$(realpath "$1")
repo=$(realpath "$(dirname "$0")/..")
src="$out/src"
jobs=$(nproc)

mkdir -p "$out" "$src"

# Downloads a tarball once, checks its SHA-256 and unpacks it.
fetch()
{
    url=$1
    sha=$2
    file="$src/$(basename "$url")"

    if [ ! -f "$file" ]; then
        curl -fL --proto '=https' -o "$file.part" "$url"
        mv "$file.part" "$file"
    fi

    echo "$sha  $file" | sha256sum -c -

    tar -C "$src" -xf "$file" --skip-old-files
}

build_kernel()
{
    linux="$src/linux-$LINUX_VERSION"

    fetch "https://cdn.kernel.org/pub/linux/kernel/v${LINUX_VERSION%%.*}.x/linux-$LINUX_VERSION.tar.xz" \
        "$LINUX_SHA256"

    make -C "$linux" O="$out/linux" ARCH=arm64 defconfig
    "$linux/scripts/config" --file "$out/linux/.config" \
        --enable ARCH_K3 \
        --enable TI_SCI_PROTOCOL \
        --enable TI_MESSAGE_MANAGER \
        --enable TI_SCI_CLK \
        --enable TI_SCI_PM_DOMAINS \
        --enable RESET_TI_SCI \
        --enable SERIAL_8250 \
        --enable SERIAL_8250_CONSOLE \
        --enable SERIAL_8250_OMAP \
        --enable BLK_DEV_INITRD
    make -C "$linux" O="$out/linux" ARCH=arm64 olddefconfig
    make -C "$linux" O="$out/linux" ARCH=arm64 -j"$jobs" Image
    cp "$out/linux/arch/arm64/boot/Image" "$out/Image"
}

build_dtb()
{
    linux="$src/linux-$LINUX_VERSION"

    cpp -nostdinc -undef -x assembler-with-cpp -D__DTS__ \
        -I "$linux/include" -I "$linux/scripts/dtc/include-prefixes" \
        "$repo/tests/dts/am64x-bare.dts" \
        | dtc -I dts -O dtb -o "$out/am64x-bare.dtb" -
}

build_initramfs()
{
    busybox="$src/busybox-$BUSYBOX_VERSION"
    root="$out/rootfs"

    fetch "https://busybox.net/downloads/busybox-$BUSYBOX_VERSION.tar.bz2" "$BUSYBOX_SHA256"

    # TC doesn't build with current kernel headers; SHA hardware acceleration is x86-only in 1.37.
    mkdir -p "$out/busybox"
    make -C "$busybox" O="$out/busybox" defconfig
    sed -i -e 's/^# CONFIG_STATIC is not set/CONFIG_STATIC=y/' \
        -e 's/^CONFIG_TC=y/# CONFIG_TC is not set/' \
        -e 's/^CONFIG_SHA1_HWACCEL=y/# CONFIG_SHA1_HWACCEL is not set/' \
        -e 's/^CONFIG_SHA256_HWACCEL=y/# CONFIG_SHA256_HWACCEL is not set/' \
        -e "s/^CONFIG_CROSS_COMPILER_PREFIX=.*/CONFIG_CROSS_COMPILER_PREFIX=\"$CROSS_COMPILE\"/" \
        "$out/busybox/.config"
    make -C "$out/busybox" -j"$jobs"

    rm -rf "$root"
    make -C "$out/busybox" CONFIG_PREFIX="$root" install
    mkdir -p "$root/proc" "$root/sys" "$root/dev"
    cp "$repo/tests/guest/init" "$root/init"
    chmod +x "$root/init"

    (cd "$root" && find . | cpio -o -H newc --quiet) | gzip -9 > "$out/initramfs.cpio.gz"
}

build_kernel
build_dtb
build_initramfs
echo "guest artifacts in $out"
