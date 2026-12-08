# Roadmap: virtual-am64x

Status: Approved · Last updated: 2026-12-08

Milestones run in order. Each one has exit criteria; a milestone is done only when its tests pass
in CI. Acceptance criteria (AC-n) refer to [spec.md](spec.md) §6.

| Milestone | Content | Exit criteria |
| --- | --- | --- |
| **M0 Docs** ✅ | spec, architecture, roadmap, glossary | Docs approved |
| **M1 Skeleton** ✅ | QEMU pinned (`qemu.lock`), glue patch, Makefile, CI, `SECURITY.md`, SPDX headers; `ti-am64x` SoC with full memory map of logging stubs; 2× A53 + GICv3 (generic timer at the GTC rate, 200 MHz); MAIN UART0; DDR; MSRAM; minimal TI-SCI model (secure proxy, version, device/clock get/set) so stock K3 drivers probe; `am64x-bare` machine + minimal DT | AC-1 for modeled blocks; AC-2 |
| **M2 Storage + U-Boot** ✅ | MMCSD0/1 (own SDHCI model), eMMC with boot partitions; U-Boot proper as entry (BL33); `device-type`; test SD image | AC-3, AC-6 (for SD/eMMC) |
| **M3 A53 SPL** | GTC model (programmed by the R5 SPL, read by TF-A); QEMU's built-in PSCI replaced by TF-A on the `tispl.bin` entry; TI-SCI processor control and security services used by TF-A/OP-TEE (firewalls recorded, derived key, OTP revisions); control modules and SA2UL TRNG; entry at `tispl.bin` (unsigned images; signed ones with M4) | AC-4 |
| **M4 R5 boot chain** | R5FSS0/1 with TCMs and VIM; ROM model with boot-mode pins; X.509 HS-FS parsing + hash check, shared with TIFS `PROC_AUTH_BOOT_IMAGE` (signed `tispl.bin`/`u-boot.img`); DDRSS model; OSPI + NOR flash; GP property; eMMC boot partitions large enough for TI's layout | AC-5, AC-6 (OSPI) |
| **M5 Reference-board peripherals** | Interrupt routers, timers, watchdog, GPIO, I2C (moved from M2: nothing in the M2 boot paths uses them); K3 DMA (BCDMA/PKTDMA, rings, PSI-L); CPSW3G + MDIO; MCAN; SPI; USB; remaining blocks used by `k3-am642-tqma64xxl-mbax4xxl.dts` | Reference BSP boots on `am64x-bare` + board-repo prototype with no unexpected stub access |
| **M6 Remote cores** | Linux remoteproc/RPMsg on R5F×4 and M4F (mailboxes, spinlocks, IPC) | AC-7 |
| **M7 ICSSG + PRU** | ICSSG memories, INTC, MII_RT, PRU/RTU/TX_PRU interpreter | AC-8 |
| **M8 Release** | Deterministic record/replay CI job; signed OCI container + SBOM; interface v1.0.0 frozen for the board repo | AC-9, AC-10 |

After M8 the STKa64xxL board repo (TQMa64xxL SoM + MBa64xxL baseboard) starts against interface
v1.0.0. It may start earlier against a pre-1.0 interface, accepting breaking changes.

Ordering rules:
- Nothing is functionally modeled until a reference driver or test needs it; until then it stays
  a logging stub.
- QEMU is bumped only between milestones.
