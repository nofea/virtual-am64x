#!/bin/sh
# SPDX-License-Identifier: MIT
#
# Builds the test guest for am64x-bare:
#  - Image, initramfs.cpio.gz, am64x-bare.dtb: direct kernel boot (AC-2);
#  - u-boot.bin: U-Boot proper with am64x-bare.dtb as its control devicetree (bl33= entry);
#  - tispl.bin: TF-A (bl31.bin), OP-TEE (tee-raw.bin) and the A53 SPL, packaged by U-Boot's
#    binman (tispl= entry, AC-4); u-boot.img: U-Boot proper as the A53 SPL loads it;
#  - sd.img: bootable SD card (FAT boot partition with u-boot.img and extlinux, ext4 BusyBox
#    rootfs) (AC-3, AC-4).
#
# Usage: build-guest.sh <output-dir>
# Versions and checksums are the pins in sources.lock (doc/spec.md, reference software).

set -eu

CROSS_COMPILE=aarch64-linux-gnu-
export CROSS_COMPILE

# SD card layout. QEMU requires SD cards up to 2 GiB to be a power of 2 in size.
SD_IMAGE_MIB=128
BOOT_PART_START_MIB=1
BOOT_PART_MIB=64

# MBR disk ID of sd.img; the kernel finds its root filesystem as PARTUUID=<id>-02, so the same
# image boots from either MMCSD host.
DISK_ID=0x7a3d6400
ROOT_PARTUUID=7a3d6400-02

out=$(realpath "$1")
repo=$(realpath "$(dirname "$0")/..")
src="$out/src"
jobs=$(nproc)

. "$repo/sources.lock"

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

    # Built in, not modules: the guest has no module tree and mounts its root from MMC.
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
        --enable BLK_DEV_INITRD \
        --enable MMC \
        --enable MMC_BLOCK \
        --enable MMC_SDHCI \
        --enable MMC_SDHCI_PLTFM \
        --enable MMC_SDHCI_AM654 \
        --enable EXT4_FS \
        --enable DEVTMPFS \
        --enable DEVTMPFS_MOUNT
    make -C "$linux" O="$out/linux" ARCH=arm64 olddefconfig
    make -C "$linux" O="$out/linux" ARCH=arm64 -j"$jobs" Image
    cp "$out/linux/arch/arm64/boot/Image" "$out/Image"
}

# Padding leaves room for the nodes and properties U-Boot adds before booting Linux.
build_dtb()
{
    linux="$src/linux-$LINUX_VERSION"

    cpp -nostdinc -undef -x assembler-with-cpp -D__DTS__ \
        -I "$linux/include" -I "$linux/scripts/dtc/include-prefixes" \
        "$repo/tests/dts/am64x-bare.dts" \
        | dtc -I dts -O dtb -p 4096 -o "$out/am64x-bare.dtb" -
}

# TF-A BL31 for K3 "lite" boards (AM64x), with OP-TEE as its secure payload. It runs as the
# A53 reset vector (RESET_TO_BL31), as TI's build for AM64x does.
build_tfa()
{
    tfa="$src/tfa"

    "$repo/scripts/fetch-git.sh" "$repo/sources.lock" TFA "$tfa"
    make -C "$tfa" BUILD_BASE="$out/tfa" ARCH=aarch64 PLAT=k3 TARGET_BOARD=lite SPD=opteed \
        -j"$jobs" bl31
    cp "$out/tfa/k3/lite/release/bl31.bin" "$out/bl31.bin"
}

# OP-TEE OS for AM64x; only the 64-bit TA dev kit, so no 32-bit cross compiler is needed.
build_optee()
{
    optee="$src/optee"

    "$repo/scripts/fetch-git.sh" "$repo/sources.lock" OPTEE "$optee"
    make -C "$optee" O="$out/optee" PLATFORM=k3-am64x CFG_ARM64_core=y \
        CROSS_COMPILE64="$CROSS_COMPILE" CFG_USER_TA_TARGETS=ta_arm64 -j"$jobs"
    cp "$out/optee/core/tee-raw.bin" "$out/tee-raw.bin"
}

# U-Boot for K3 A53 cores (A53 SPL and U-Boot proper), with am64x-bare.dts as its only control
# devicetree. The devicetree and its U-Boot additions (bootph tags, binman images) are copied
# into U-Boot's tree, so binman packages tispl.bin and u-boot.img with TI's own templates.
# Only the unsigned images are used: signed ones need TIFS image authentication (M4).
build_uboot()
{
    uboot="$src/u-boot"
    config="$out/u-boot/.config"

    "$repo/scripts/fetch-git.sh" "$repo/sources.lock" UBOOT "$uboot"
    cp "$repo/tests/dts/am64x-bare.dts" "$uboot/dts/upstream/src/arm64/ti/k3-am64x-bare.dts"
    cp "$repo/tests/dts/am64x-bare-u-boot.dtsi" "$uboot/arch/arm/dts/k3-am64x-bare-u-boot.dtsi"

    make -C "$uboot" O="$out/u-boot" am64x_evm_a53_defconfig
    "$uboot/scripts/config" --file "$config" \
        --set-str DEFAULT_DEVICE_TREE ti/k3-am64x-bare \
        --set-str OF_LIST ti/k3-am64x-bare \
        --set-str SPL_OF_LIST ti/k3-am64x-bare \
        --disable MULTI_DTB_FIT \
        --disable SPL_MULTI_DTB_FIT
    make -C "$uboot" O="$out/u-boot" olddefconfig
    make -C "$uboot" O="$out/u-boot" BL31="$out/bl31.bin" TEE="$out/tee-raw.bin" \
        -j"$jobs"

    cp "$out/u-boot/u-boot.bin" "$out/u-boot.bin"
    cp "$out/u-boot/tispl.bin_unsigned" "$out/tispl.bin"
    cp "$out/u-boot/u-boot.img_unsigned" "$out/u-boot.img"
}

build_busybox()
{
    busybox="$src/busybox-$BUSYBOX_VERSION"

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
}

# Installs BusyBox and the kernel filesystem mount points into a directory.
# $1: root directory, recreated.
install_busybox()
{
    root=$1

    rm -rf "$root"
    make -C "$out/busybox" CONFIG_PREFIX="$root" install
    mkdir -p "$root/proc" "$root/sys" "$root/dev" "$root/tmp" "$root/root"
}

build_initramfs()
{
    root="$out/rootfs"

    install_busybox "$root"
    cp "$repo/tests/guest/init" "$root/init"
    chmod +x "$root/init"

    (cd "$root" && find . | cpio -o -H newc --quiet) | gzip -9 > "$out/initramfs.cpio.gz"
}

# FAT boot partition: u-boot.img for the A53 SPL; kernel, devicetree and the extlinux menu that
# U-Boot's bootflow finds.
# $1: output partition image.
build_boot_partition()
{
    part=$1

    rm -f "$part"
    mkfs.vfat -F 32 -n BOOT -C "$part" $((BOOT_PART_MIB * 1024))
    mmd -i "$part" ::/extlinux
    mcopy -i "$part" "$out/Image" "$out/am64x-bare.dtb" "$out/u-boot.img" ::/
    sed "s/@ROOT_PARTUUID@/$ROOT_PARTUUID/" "$repo/tests/guest/boot/extlinux/extlinux.conf" \
        | mcopy -i "$part" - ::/extlinux/extlinux.conf
}

# ext4 root partition: BusyBox with the files in tests/guest/rootfs.
# $1: output partition image.
# $2: partition size in MiB.
build_root_partition()
{
    part=$1
    size_mib=$2
    root="$out/sdroot"

    install_busybox "$root"
    cp -R "$repo/tests/guest/rootfs/." "$root/"
    chmod +x "$root/etc/init.d/rcS"

    rm -f "$part"
    mkfs.ext4 -q -L rootfs -E root_owner=0:0 -d "$root" "$part" "${size_mib}M"
}

build_sd_image()
{
    image="$out/sd.img"
    root_start_mib=$((BOOT_PART_START_MIB + BOOT_PART_MIB))
    root_mib=$((SD_IMAGE_MIB - root_start_mib))

    build_boot_partition "$out/boot.part"
    build_root_partition "$out/root.part" "$root_mib"

    rm -f "$image"
    truncate -s "${SD_IMAGE_MIB}M" "$image"
    sfdisk --quiet "$image" <<EOF
label: dos
label-id: $DISK_ID
start=${BOOT_PART_START_MIB}MiB, size=${BOOT_PART_MIB}MiB, type=c, bootable
start=${root_start_mib}MiB, type=83
EOF
    dd if="$out/boot.part" of="$image" bs=1M seek="$BOOT_PART_START_MIB" conv=notrunc status=none
    dd if="$out/root.part" of="$image" bs=1M seek="$root_start_mib" conv=notrunc status=none
    rm -f "$out/boot.part" "$out/root.part"
}

build_kernel
build_dtb
build_tfa
build_optee
build_uboot
build_busybox
build_initramfs
build_sd_image
echo "guest artifacts in $out"
