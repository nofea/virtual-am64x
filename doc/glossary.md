# Glossary: virtual-am64x

Last updated: 2026-12-08 (M3)

| Term | Meaning |
| --- | --- |
| AM64x | TI Sitara SoC family (AM6442, AM6441, AM6422, AM6421, AM6412, AM6411) with A53, R5F, M4F and PRU-ICSSG cores |
| K3 | TI's SoC architecture generation shared by AM64x, AM62x, AM65x, J7 etc. |
| TRM | Technical Reference Manual; for AM64x, document SPRUIM2. Source of truth for registers |
| A53 | Arm Cortex-A53 cores running TF-A, OP-TEE, U-Boot and Linux |
| R5F / R5FSS | Arm Cortex-R5F cores, grouped in R5F subsystems (R5FSS0, R5FSS1), each with two cores that run in split or lockstep mode |
| M4F | Arm Cortex-M4F in the MCU domain, often used as an isolated safety/monitor core |
| VIM | Vectored Interrupt Manager, the R5F interrupt controller |
| TCM | Tightly coupled memory (ATCM/BTCM) of each R5F core |
| MSRAM | On-chip SRAM, where the ROM loads the R5 SPL |
| DDRSS | DDR subsystem (controller + PHY); SPL initialises and trains it |
| PRU-ICSSG / ICSSG | Programmable Real-time Unit Industrial Communication Subsystem (Gigabit). Two per AM64x, each with PRU, RTU_PRU and TX_PRU cores |
| PRU / RTU_PRU / TX_PRU | 32-bit deterministic cores inside an ICSSG, one instruction per cycle |
| MII_RT | ICSSG block connecting PRU cores to Ethernet MII |
| CPSW3G | TI 3-port Gigabit Ethernet switch (host port + 2 external ports) |
| MCAN | Bosch M_CAN controller with CAN FD |
| OSPI | Octal SPI controller (Cadence), used for NOR boot flash |
| MMCSD | SD/eMMC host controller (SDHCI compatible) |
| SDHCI | SD Host Controller Interface: the standard register set of SD/eMMC hosts that the MMCSD implements |
| ADMA2 | SDHCI's DMA engine that follows a table of descriptors (address, length, attributes) in memory |
| Auto-CMD12 / Auto-CMD23 | SDHCI features where the host itself sends STOP_TRANSMISSION after, or SET_BLOCK_COUNT before, a multi-block transfer |
| CQHCI | Command Queueing Host Controller Interface, the eMMC command queue engine next to the SDHCI registers (not modeled) |
| eMMC boot partitions | Two small hardware partitions (boot0, boot1) of an eMMC, separate from the user area; the ROM can boot from them |
| BL31 | TF-A's runtime firmware at EL3 (secure monitor, PSCI); on K3 it is the A53 reset vector |
| BL32 | The secure payload TF-A starts before BL33: OP-TEE |
| BL33 | The non-secure payload TF-A starts after itself: on K3 the A53 SPL, otherwise U-Boot proper |
| PSCI | Arm Power State Coordination Interface: the SMC calls an OS uses to start, stop and reset cores and the system; TF-A implements it with TI-SCI processor and device messages |
| FIT | Flattened Image Tree: U-Boot's image format, a devicetree listing images (data, load address, OS) and configurations |
| binman | U-Boot's image packager; builds `tispl.bin` and `u-boot.img` from a description in the devicetree |
| Secure header | 4-byte prefix (checksum, reserved) of TI-SCI messages from secure hosts such as TF-A and OP-TEE |
| SA2UL | Security accelerator ultra-lite: crypto engines and the EIP-76D true random number generator OP-TEE uses |
| HUK / DKEK | Hardware unique key OP-TEE derives its storage keys from; on K3, TIFS derives it (DKEK) from a label and context |
| Firewall region | Address range with per-privilege access rules, owned and programmed through TI-SCI (recorded, not enforced, in this model) |
| CTRL_MMR | Control module register blocks (IDs, boot-mode status DEVSTAT, pin mux), locked per 16 KiB partition until kick values are written |
| extlinux | Boot menu format (`extlinux/extlinux.conf`) that U-Boot's bootflow finds on a partition |
| PARTUUID | Identifier of a disk partition (for MBR: disk ID plus partition number), used to name the root filesystem independently of the device |
| GTC | Global Timebase Counter: the system counter feeding the A53 generic timers; the R5 SPL enables it and records its rate in CNTFID0 before starting the A53s |
| BCDMA / PKTDMA | Block-copy and packet DMA engines of K3 |
| PSI-L | Packet Streaming Interface Link connecting peripherals to DMA |
| Ring accelerator | Hardware queues used by K3 DMA |
| Interrupt router / aggregator (INTR / INTA) | K3 blocks routing peripheral and DMA events to cores; configured through TI-SCI |
| Secure proxy | Hardware mailbox threads used to exchange TI-SCI messages |
| TIFS | TI Foundational Security firmware, runs on the security core and serves TI-SCI; in this project replaced by a behaviour model |
| SYSFW / DMSC | System firmware / Device Management and Security Controller; older names for TIFS and its host |
| TI-SCI | TI System Control Interface: the message protocol for resource, power, clock, processor and security management |
| Board config | Configuration blobs the R5 SPL sends to TIFS (resource partitioning, PM, security) |
| GP / HS-FS / HS-SE | Device security types: General Purpose (no security), High-Security Field-Securable (security not yet enforced), High-Security Security-Enforced (keys enforced) |
| X.509 boot certificate | Certificate prepended to `tiboot3.bin` and other images carrying hashes and load info that the ROM checks |
| `tiboot3.bin` | First-stage image the ROM loads: R5 SPL (+ TIFS on HS devices) |
| `tispl.bin` | FIT image with TF-A, OP-TEE, A53 SPL and DTB |
| `u-boot.img` | U-Boot proper for the A53 |
| SPL | Secondary Program Loader, the small early stage of U-Boot |
| TF-A | Trusted Firmware-A, secure monitor on the A53 |
| OP-TEE | Open-source trusted execution environment on the A53 |
| Boot mode pins | BOOTMODE[15:0] pins sampled at reset that select the ROM boot device |
| remoteproc / RPMsg | Linux frameworks to load firmware onto remote cores and to message them |
| BSP | Board Support Package: bootloaders, kernel, devicetree, root filesystem, OS configuration |
| meta-tq | TQ's Yocto layer providing the TQMa64xxL BSP |
| SoM | System on Module: here the TQMa64xxL (SoC + DDR + eMMC + NOR + PMIC + EEPROM) |
| STKa64xxL | TQ starter kit: TQMa64xxL SoM on MBa64xxL baseboard |
| Connection-point interface | The versioned set of SoC properties, buses, GPIO lines and slots that boards use (see architecture.md) |
| Logging stub | A placeholder model for an unmodeled block that logs every access |
| QEMU | The open-source emulator this project builds on |
| QOM | QEMU Object Model: how devices, buses and machines are defined and composed |
| Machine | A QEMU board definition that creates the SoC and attaches board parts |
| TCG / MTTCG | Tiny Code Generator, QEMU's CPU JIT; MTTCG runs each guest core on its own host thread |
| icount | QEMU mode where virtual time advances by instructions executed, giving determinism |
| Record/replay | QEMU feature to record a run's nondeterministic inputs and replay it exactly |
| qtest | QEMU's framework for register-level device tests without guest software |
| gdbstub | QEMU's GDB server for debugging guest code |
| QMP | QEMU Machine Protocol, JSON control interface |
| chardev | QEMU host-side character backend (stdio, socket, file) attached to a UART |
