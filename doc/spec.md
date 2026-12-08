# Specification: virtual-am64x

Status: Approved · Last updated: 2026-12-08 (M3)

This is the project-wide specification. It says *what* the virtual AM64x must do and how we know it
does it. *How* it is built lives in [architecture.md](architecture.md), *when* in
[roadmap.md](roadmap.md), and terms are defined in [glossary.md](glossary.md).

## 1. Purpose

Provide a virtual Texas Instruments AM64x (AM642/AM644/AM643 family) SoC that runs **unmodified
software built for real hardware**, so that a Board Support Package (bootloaders, TF-A, OP-TEE,
kernel, devicetree, root filesystem, OS) and the applications on top can be **validated without
physical boards**.

The SoC is a self-contained component that a virtual board plugs in. The first board to consume it
is a virtual TQ STKa64xxL (TQMa64xxL module on MBa64xxL baseboard), developed later in a
**separate repository** that includes this one.

## 2. Users and use

| User | Use |
| --- | --- |
| BSP developer | Boot and debug the BSP built from meta-tq / mainline on a workstation |
| Application developer | Run and test applications on the BSP's root filesystem |
| CI pipeline | Boot every BSP build automatically and run test suites against it |
| Board-model developer | Build virtual boards on top of the SoC's public interface |

Hosts: Linux x86_64 workstations and CI runners.

## 3. Scope

### In scope

- **R-FID** Instruction-accurate CPUs and register-accurate peripherals. Software sees the same
  registers, interrupts, DMA behaviour and boot flow as on silicon, within the accuracy in §5.
- **R-CORES** All Arm cores execute code: 2× Cortex-A53, 4× Cortex-R5F (two clusters), 1× Cortex-M4F.
  All PRU-ICSSG cores (per ICSSG: 2 PRU, 2 RTU_PRU, 2 TX_PRU; two ICSSGs) execute PRU firmware.
- **R-BOOT** The full boot chain runs from flashed media: ROM → `tiboot3.bin` (R5 SPL) →
  `tispl.bin` (TF-A, OP-TEE, A53 SPL) → `u-boot.img` → kernel + devicetree → root filesystem.
  Direct kernel boot (`-kernel/-dtb/-initrd`) is also supported.
- **R-ROM** The boot ROM is emulated behaviourally: it reads the boot-mode pins, loads `tiboot3.bin`
  from the selected media, parses its X.509 boot certificate and starts the R5 SPL.
- **R-TIFS** The TIFS security firmware is emulated behaviourally: TI-SCI messages over the secure
  proxy are answered as TIFS would (resource management, power/clock management, processor
  control, security services needed by the BSP).
- **R-DEVTYPE** Device type HS-FS by default: the boot certificate is parsed and image hashes are
  verified; customer keys are not enforced. GP selectable by a property.
- **R-MEDIA** Boot and storage media are backed by host image files: SD card, eMMC (with boot
  partitions), OSPI/QSPI NOR. Writes from U-Boot or Linux persist across virtual power cycles, so
  the BSP can be flashed offline (write the image file) or from inside the guest (`mmc write`,
  `sf update`, `dd`, update tools).
- **R-PERIPH** Every block of the AM64x memory map exists. Blocks used by the reference board
  devicetree (`k3-am642-tqma64xxl-mbax4xxl.dts`) are functional models; all others are stubs
  that log each access.
- **R-IFACE** The SoC exposes a documented, versioned connection-point interface (UARTs, I2C, SPI,
  GPIO, Ethernet ports, CAN, USB, MMC/OSPI slots, DDR size, boot-mode pins, device type) that
  boards use. Boards never reach past it.
- **R-BARE** A minimal test machine, `am64x-bare` (SoC + DDR + SD slot + UART console), with a
  matching minimal devicetree kept in `tests/`.
- **R-DET** Default fast mode (multi-threaded TCG). A deterministic mode (`-icount` with
  record/replay) reproduces any run exactly.
- **R-DIAG** Every unmodeled register access, every unsupported TI-SCI message and every guest
  error is reported through QEMU logging/trace events with the block name and offset.
- **R-DELIVER** Delivered as a source build and as a versioned OCI container image.

### Out of scope (non-goals)

- Cycle accuracy, cache/pipeline/interconnect timing, power consumption.
- Executing TI's ROM code or TIFS/SYSFW binaries.
- HS-SE secure-boot key enforcement (deferred; may become a later requirement).
- Analog behaviour (ADC signal fidelity beyond register level, PHY electrical behaviour).
- Board-level parts (PMIC, RTC, EEPROMs, sensors, PHYs on the board): these belong to the board repo.
- Windows/macOS hosts.
- Upstreaming to QEMU.

## 4. Reference software

Correctness is measured by unmodified reference software running on the model. Exact versions are
pinned here and bumped deliberately, each bump with a passing acceptance run.

Pins live in `sources.lock`.

| Role | Software | Pinned version |
| --- | --- | --- |
| Primary BSP | TQ `meta-tq` (Yocto scarthgap), machine `tqma64xxl-mbax4xxl` | TBD at M2, first boot from media (latest seen: `scarthgap.TQ.ARM.BSP.0011`) |
| Secondary | Mainline Linux (test guest, `scripts/build-guest.sh`) | v7.3.8 |
| Secondary | Mainline U-Boot (test guest, `am64x_evm_a53_defconfig` with `am64x-bare.dts` in its tree; A53 SPL, `tispl.bin`, `u-boot.img`) | v2026.07 (ece349ad…) |
| Secondary | Mainline TF-A (`k3`, `lite` board), OP-TEE (`k3-am64x`) | TF-A v2.16.0 (87cc2300…), OP-TEE 4.11.0 (f54190f2…) |
| Test rootfs | BusyBox (static initramfs) | 1.37.0 |
| Emulator base | QEMU (fetched into `qemu/`) | v11.1.4 (d82d1839…) |
| Hardware reference | AM64x Technical Reference Manual (SPRUIM2), AM64x datasheet, TI-SCI documentation | Revision recorded at M1 |

## 5. Accuracy requirements

| Area | Requirement |
| --- | --- |
| Instruction execution | Architecturally correct for Armv8-A (A53), Armv7-R (R5F), Armv7E-M (M4F), PRU ISA |
| Registers | Reset values, read/write masks and side effects as per TRM for modeled blocks |
| Interrupts | Correct routing through interrupt routers / GIC / VIMs as configured by TI-SCI |
| Time | Timers, watchdogs, UART baud, CAN bit timing correct in **virtual** time; no dependence on host speed |
| PRU | One instruction per PRU cycle in virtual time |
| DMA | Functionally correct data movement and completion signalling; no bandwidth modelling |

## 6. Acceptance criteria

Each boot stage has a test that must pass in CI on `am64x-bare`, and (later, in the board repo) on
the STKa64xxL board model.

| ID | Criterion |
| --- | --- |
| AC-1 | qtest suites pass for every modeled block (reset values, register semantics, interrupts) |
| AC-2 | Mainline Linux boots to a shell via direct kernel boot with the minimal devicetree; no unexpected stub accesses during boot |
| AC-3 | U-Boot proper loads kernel + DT + rootfs from an SD image and boots to login |
| AC-4 | `tispl.bin` (TF-A + OP-TEE + A53 SPL) runs from SD/eMMC and hands over to U-Boot proper |
| AC-5 | Unmodified HS-FS `tiboot3.bin` boots from SD, eMMC boot partition and OSPI NOR via the boot-mode pins; a corrupted image is rejected like silicon would |
| AC-6 | Image written from inside the guest (U-Boot and Linux) persists and boots on the next power cycle |
| AC-7 | Linux remoteproc loads and starts firmware on each R5F and the M4F; RPMsg echo test passes |
| AC-8 | ICSSG Ethernet firmware from the reference BSP brings up PRU Ethernet ports; traffic passes to the host |
| AC-9 | Same image + same seed in deterministic mode produces byte-identical console output across 3 runs |
| AC-10 | A full reference BSP boot (ROM → login) completes in under 5 minutes wall clock on a 4-core CI runner (assumption; see architecture.md) |

## 7. Constraints

- **Licensing:** C model sources are GPL-2.0-or-later (they link into QEMU); docs, tests and
  scripts are MIT. To be confirmed by someone qualified in licensing, including the use of
  TRM-derived register data.
- **Code style:** our sources follow the project's readable-code rules (Allman braces, Doxygen
  comment on every function and type). The small glue patch inside QEMU follows QEMU style.
- **Security:** guest images are untrusted input; the emulator runs unprivileged; control
  interfaces (QMP, monitor, gdbstub) are bound to unix sockets or localhost only.
