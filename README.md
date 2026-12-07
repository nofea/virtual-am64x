# virtual-am64x

A virtual TI AM64x SoC, built on QEMU, that runs unmodified BSP software (bootloaders, TF-A,
OP-TEE, Linux, devicetree, rootfs, R5F/M4F/PRU firmware) for validation without hardware. Virtual
boards, such as a TQ STKa64xxL, plug the SoC in from their own repositories.

## Documents

- [doc/spec.md](doc/spec.md): requirements and acceptance criteria
- [doc/architecture.md](doc/architecture.md): components, SoC interface, decisions, security
- [doc/roadmap.md](doc/roadmap.md): milestones
- [doc/glossary.md](doc/glossary.md): terms

## License

Device model sources (C, linked into QEMU) are GPL-2.0-or-later. Documentation, tests and scripts
are MIT (see [LICENSE](LICENSE)). Each source file carries an SPDX header.
