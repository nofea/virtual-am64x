# virtual-am64x

A virtual TI AM64x SoC, built on QEMU, that runs unmodified BSP software (bootloaders, TF-A,
OP-TEE, Linux, devicetree, rootfs, R5F/M4F/PRU firmware) for validation without hardware. Virtual
boards, such as a TQ STKa64xxL, plug the SoC in from their own repositories.

## Quick start

Needs Linux x86_64, git and podman. All builds and tests run in a container.

```sh
make container                      # build/test image
make check                          # fetch pinned QEMU, build it + test guest, run all tests
```

Boot the test guest by hand:

```sh
make shell
build/qemu/qemu-system-aarch64 -M am64x-bare -nographic \
    -kernel build/guest/Image -initrd build/guest/initramfs.cpio.gz \
    -dtb build/guest/am64x-bare.dtb -append console=ttyS2,115200n8 \
    -d unimp,guest_errors
```

`-d unimp` logs every access to a block that isn't modeled yet, with its name.

## Documents

- [doc/spec.md](doc/spec.md): requirements and acceptance criteria
- [doc/architecture.md](doc/architecture.md): components, SoC interface, decisions, security
- [doc/roadmap.md](doc/roadmap.md): milestones
- [doc/glossary.md](doc/glossary.md): terms

## License

Device model sources (C, linked into QEMU) are GPL-2.0-or-later. Documentation, tests and scripts
are MIT (see [LICENSE](LICENSE)). Each source file carries an SPDX header.
