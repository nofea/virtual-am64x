# Architecture: virtual-am64x

Status: Approved · Last updated: 2026-12-08 (M3)

Requirements are in [spec.md](spec.md); milestones in [roadmap.md](roadmap.md); terms in
[glossary.md](glossary.md).

## Overview

The virtual AM64x is a set of device models compiled into a pinned QEMU. The SoC is one QEMU
object (a QOM container device, `ti-am64x`) that owns all cores, the memory map and every on-chip
peripheral. A **machine** (board) creates the SoC, sets its properties, and attaches off-chip
parts to the SoC's connection points. This repo ships one tiny machine, `am64x-bare`, for testing.
The STKa64xxL board lives in a separate repo that includes this one.

Software runs exactly as on silicon from the first byte after the ROM: the ROM and the TIFS
security firmware are replaced by **behaviour models** written in C, because TI's binaries can't
be executed. Everything after them (R5 SPL, TF-A, OP-TEE, U-Boot, Linux, R5F/M4F/PRU firmware)
is the real, unmodified BSP.

```mermaid
flowchart TB
    subgraph host["Host (Linux x86_64, unprivileged user)"]
        files["Image files<br/>SD / eMMC / OSPI"]
        ctl["Control: QMP / monitor / gdbstub<br/>(unix socket or localhost)"]
        net["Host network<br/>(user-mode net default)"]
        subgraph qemu["QEMU process (pinned version + our models)"]
            subgraph board["Machine: am64x-bare (here) / mba64xxl (board repo)"]
                subgraph soc["SoC: ti-am64x"]
                    a53["A53 cluster ×2<br/>(GICv3)"]
                    r5["R5FSS0/1 ×4<br/>(VIM)"]
                    m4["M4F (MCU domain)"]
                    rom["ROM behaviour model"]
                    tifs["TIFS / TI-SCI model<br/>(secure proxy)"]
                    icssg["ICSSG0/1<br/>(PRU interpreter)"]
                    periph["Peripheral models<br/>UART, I2C, SPI, GPIO, MMC, OSPI,<br/>CPSW3G, MCAN, USB, DMA, timers…"]
                    stubs["Logging stubs<br/>(rest of memory map)"]
                end
                parts["Board parts<br/>(DDR size, slots, chardevs, NICs)"]
            end
        end
    end
    guest["Untrusted guest software<br/>(BSP images under test)"]

    files -- "TB1: guest-controlled data" --> qemu
    guest -. runs inside .-> soc
    ctl -- "TB2: control plane" --> qemu
    qemu -- "TB3: guest network traffic" --> net
    parts --- soc
```

Trust boundaries: **TB1** image contents are written by the guest or by untrusted builds and are
parsed by our ROM model and QEMU block layer; **TB2** control sockets give full control of the
process; **TB3** guest network traffic reaches the host network stack.

## Components

| Component | Path | Type | Language | Responsibility |
| --- | --- | --- | --- | --- |
| QEMU | `sources.lock` → `qemu/` (fetched by `scripts/fetch-git.sh`, git-ignored; v11.1.4) | Emulator base | C | CPUs (TCG), block layer, SD/eMMC card models, chardevs, netdevs, timers, qtest |
| Build glue | `glue/*.patch`, `scripts/qemu-link-external.py` | Build hook | meson/Kconfig, Python | The patch makes QEMU enter `hw/external/`; the script links external trees there in order (this repo first, a board repo after it) |
| SoC container | `src/soc/ti-am64x.c`, public header `src/include/vam64x/ti-am64x.h` | QOM device `ti-am64x` | C | Creates cores, memory map, peripherals; exposes the connection-point interface |
| A53 cluster | `src/soc/ti-am64x.c` | QEMU `cortex-a53` ×2 + GICv3 | C | Generic timer at 200 MHz (GTC rate); core 1 starts powered off; GIC with security extensions (secure and non-secure groups, as the GIC-500) |
| GTC | `src/soc/ti-k3-gtc.c` | QOM device | C | Control frame of the global timebase counter at 0x00A9_0000: CNTCR (EN, HDBG), CNTCV counting at 200 MHz in virtual time while enabled, CNTFID0 (written by the R5 SPL, read by TF-A). Clearing EN doesn't stop the cores' generic timers |
| Control modules | `src/soc/ti-k3-ctrl-mmr.c` | QOM device ×4 | C | CTRL_MMR0, MCU_CTRL_MMR0, PADCFG_MMR1, MCU_PADCFG_MMR1: per-partition lock kicks; fixed registers from the SoC (JTAG_ID of AM64x SR2.0, JTAG_DEVICE_ID, MAIN_DEVSTAT = `boot-mode`); everything else logged |
| SA2UL | `src/soc/ti-k3-sa2ul.c` | QOM device | C | Engine enables (TRNG only) and the EIP-76D TRNG OP-TEE uses; random bits from QEMU's guest RNG (reproducible with `-seed`). Crypto engines stay unmodeled |
| R5F/M4F clusters | `src/soc/cpu/` (M4, M6) | QOM devices | C | R5FSS0/1 (lockstep/split mode, TCMs, VIM); M4F with its memories |
| ROM model | `src/soc/boot/` (M4) | QOM device | C | Reads boot-mode pins; loads and checks `tiboot3.bin`; starts R5 SPL |
| Secure proxy | `src/soc/ti-k3-sproxy.c` | QOM device | C | Mailbox transport: per-thread data/status/config pages, host-bound queues, interrupts |
| TIFS model | `src/soc/ti-tifs.c`, `ti-tifs-proc.c`, `ti-tifs-security.c` | QOM device | C | TI-SCI over the secure proxy for the non-secure host (Linux/U-Boot, 12) and the secure hosts TF-A (10) and OP-TEE (11), whose messages carry the secure header: version, capabilities, device and clock state (rates, mux parents), system reset and power-off; processor control (request/release/handover, boot vector and flags, status; a processor's device starts its core at the boot vector in EL3 and stops it once it halts in WFI); firewall regions (owner, settings; recorded, not enforced); SA2UL derived key; OTP revisions. SoC supplies host, clock, processor and firewall tables. Unsupported messages (including `PROC_AUTH_BOOT_IMAGE` until M4) are NAKed and logged. Also the security manager's read-only `SYS_STATUS`, reporting `device-type` |
| Peripheral models | `src/soc/ti-k3-uart.c`, more per milestone | QOM devices | C | One model per IP block, reusing QEMU's models where the IP matches (the K3 UART wraps QEMU's 16550 core) |
| MMCSD hosts | `src/soc/ti-k3-mmcsd.c` | QOM device ×2 | C | Own SDHCI 3.00 host (ADMA2, Auto-CMD12/23; each command and its data run to completion in the guest's `COMMAND` write) + subsystem/PHY registers; owns the `sd-bus` where boards attach QEMU's SD card or eMMC |
| ICSSG + PRU | `src/soc/icssg/` (M7) | QOM device | C | ICSSG memories, INTC, MII_RT/MDIO; PRU/RTU/TX_PRU instruction interpreter stepped in virtual time |
| Memory map + logging stubs | `src/soc/ti-am64x-memmap.inc` (generated by `scripts/gen-memmap.py` from Linux dtsi) | QEMU `unimplemented-device` | C | A named stub over every block, a catch-all stub over the rest of the 32-bit peripheral space; modeled blocks override both |
| `am64x-bare` machine | `src/machine/am64x-bare.c`, `am64x-bare-fit.c` | QEMU machine | C | SoC + DDR (≤ 2 GiB) + UART console + eMMC on MMCSD0 (`-drive if=sd,index=0`, 4 MiB boot partitions) + SD card on MMCSD1 (`index=1`) + BOOTMODE pins (`boot-mode=`, default SD). Starts the A53 cluster from `tispl.bin` as the R5 SPL would (`tispl=`: FIT loader, GTC programmed, core0 in EL3 at TF-A), or U-Boot proper as BL33 (`bl33=`, `bl33-addr=`), or a kernel directly (`-kernel`); the last two use QEMU's built-in PSCI |
| Tests | `tests/qtest/`, `tests/boot/`, `tests/vam64x_qtest.py`, `tests/vam64x_guest.py` | pytest | Python | Register-level tests through QEMU's qtest protocol; boot and power-cycle tests driving the guest console, with one list of expected unmodeled accesses |
| Test guest | `scripts/build-guest.sh`, `tests/dts/am64x-bare.dts`, `tests/dts/am64x-bare-u-boot.dtsi`, `tests/guest/` | Build script | sh, dts | From the pins in `sources.lock`: mainline kernel + BusyBox initramfs + minimal devicetree (direct boot); TF-A BL31 (`k3`/`lite`), OP-TEE (`k3-am64x`) and U-Boot for the A53 built with that devicetree in its tree, binman packaging the unsigned `tispl.bin` and `u-boot.img`; SD image (MBR: FAT boot partition with `u-boot.img`, `extlinux/extlinux.conf`, `Image`, DTB; ext4 BusyBox rootfs with a console login, mounted by `PARTUUID`) |
| Build environment | `container/Containerfile`, `Makefile` | OCI image | Containerfile, make | Debian-based image with QEMU build deps and the aarch64 cross toolchain; `make` verbs run inside it |
| CI | `.github/workflows/ci.yml` | GitHub Actions | YAML | `make container` + `make check` on every push and pull request |

## SoC connection-point interface

This is the **public API** consumed by board repos. It is versioned with semantic versioning
(`TI_AM64X_IFACE_VERSION`); a breaking change bumps the major version and is listed in the
changelog. Boards may use only what is listed here.

| Kind | Exposed as | Examples |
| --- | --- | --- |
| Properties | QOM properties | `device-type` (`hs-fs` default, `gp`), `ddr-size`, `part` (AM6442/AM6441/AM6422/AM6421/AM6412/AM6411), `boot-mode` (16-bit BOOTMODE pins) |
| Serial | chardev properties per UART | MAIN UART0–6, MCU UART0–1 |
| Buses | named child buses | I2C (MAIN 0–3, MCU 0–1), SPI (MAIN 0–4, MCU 0–1) |
| GPIO | named GPIO lines (in/out) | MAIN GPIO0/1, MCU GPIO0; reset and boot-mode inputs; interrupt pins |
| Storage slots | SD bus / block properties | MMCSD0 (eMMC), MMCSD1 (SD); OSPI0 flash (attached via its SPI bus) |
| Ethernet | NIC properties | CPSW3G ports 1–2; ICSSG0/1 ports; MDIO buses for board PHYs |
| CAN | CAN bus link | MCAN0/1 |
| USB / PCIe | QEMU bus | USB0; PCIe0 (shared SerDes, selected by property) |
| Power/reset | GPIO lines | PORz, warm reset, PMIC interface pins |

Board parts (PMIC, RTC, EEPROM, sensors, PHYs, GPIO expanders) are QEMU devices created by the
board and attached to these points.

**Implemented in interface v0.1.0 (M1):** `ddr` (link to the board's DDR memory region, at most
2 GiB, mapped at 0x8000_0000), `main-uart0-chardev`, and `ti_am64x_boot_cpu()` for loading a
kernel. **Added in v0.2.0 (M2):** `device-type` and `ti_am64x_mmc_bus()`, the SD bus of MMCSD0
(8-bit, eMMC) and MMCSD1 (4-bit, SD). **Added in v0.3.0 (M3):** `boot-mode` (BOOTMODE[15:0], read back as CTRLMMR_MAIN_DEVSTAT) and the
MSRAM window `TI_AM64X_MSRAM_BASE`/`TI_AM64X_MSRAM_SIZE`. The rest of the table above is added
milestone by milestone. Boards create the SoC with
`qdev_new(TYPE_TI_AM64X)`; its state struct is private to the SoC.

## Data flow

**Cold boot from media (target, M4):** the machine resets the SoC → the ROM model samples
`boot-mode`, reads `tiboot3.bin` from the selected device (SD/eMMC boot partition/OSPI), parses
the X.509 certificate, checks hashes (HS-FS) and copies the R5 SPL into MSRAM → R5FSS0 core0
starts → R5 SPL talks TI-SCI to the TIFS model through the secure proxy (board config, clocks,
DDR init against the DDRSS model) → loads `tispl.bin`, asks TIFS to start A53 core0 → TF-A,
OP-TEE, A53 SPL → U-Boot proper → kernel + DT → rootfs.

**Earlier entry points:** direct kernel boot (M1), U-Boot proper as BL33 (M2) and starting at
`tispl.bin` (M3) reuse the same SoC; the machine pre-loads images and places cores in the state the
previous stage would leave. For BL33 that is A53 core0 in non-secure EL2 at the image's entry, as
TF-A leaves it, with the GIC's interrupts in the non-secure group.

**Starting at `tispl.bin` (M3):** at power-on the machine loads the default configuration of
`tispl.bin` as the R5 SPL does: TF-A to MSRAM, OP-TEE and the A53 SPL to DDR, the SPL's devicetree
right after it (every offset, size and load range checked; signed images refused until M4). After
each reset it writes the GTC's CNTFID0 and CNTCR and starts A53 core0 in EL3 at TF-A's entry → TF-A
(host 10) talks TI-SCI, starts OP-TEE → OP-TEE (host 11) claims the SA2UL TRNG firewall, reads its
key and the TRNG → the A53 SPL (host 12) reads DEVSTAT, loads `u-boot.img` from SD (FAT) or eMMC
(raw) → U-Boot proper → kernel. PSCI from Linux goes to TF-A, which starts and stops cores with
TI-SCI processor and device messages; SYSTEM_RESET and SYSTEM_OFF become TI-SCI reset and the
release of the board's power device.

**MMC command:** the driver writes `COMMAND` → the host sends Auto-CMD23 if requested, then the
command to the card → for a data command it walks the guest's ADMA2 descriptor table and moves each
segment between card and memory → Auto-CMD12 if requested → completion status latched and the
interrupt raised, all before the write returns.

**TI-SCI request:** guest writes a message into a secure-proxy thread → model strips the secure
header if the thread belongs to a secure host and decodes the TI-SCI header (type, host, sequence) → handler for that message type updates model state (device power, clock
rate, processor state, firewall region) → response, with the secure header again for secure hosts,
written to the paired thread, interrupt raised.
Unsupported messages are NAKed and logged (`LOG_UNIMP`).

**Flashing:** writes from the guest go through the MMC/OSPI models into QEMU block devices backed
by image files, so they persist across runs.

## Key decisions

| Date | Decision | Alternatives | Why |
| --- | --- | --- | --- |
| 2026-12-07 | Run unmodified firmware: instruction-accurate CPUs, register-accurate peripherals | TLM co-design model; behavioural mock; cycle-accurate | Goal is BSP + application validation; needs real binaries, not timing |
| 2026-12-07 | Build on QEMU | Renode; SystemC/TLM; from scratch | Fastest Linux boot for CI; native SoC-device + machine split; A53/R5/M4 already emulated |
| 2026-12-07 | This repo holds our sources + docs + tests; QEMU is a pinned submodule; small stackable glue patch | Full QEMU fork; patch series | Superseded 2026-12-07 by the pinned-fetch decision below: this repo uses SHA-256 object IDs and git can't add a SHA-1 submodule |
| 2026-12-07 | Full boot chain from flashed media, delivered in phases (kernel → A53 SPL → R5 SPL) | Start at A53 stage; direct kernel only | Validates every BSP artifact that is flashed |
| 2026-12-07 | ROM and TIFS as host-side C behaviour models | Run a fake TIFS as guest code on an emulated M3 | TI binaries can't be run; host-side model is simplest and deterministic (delegated) |
| 2026-12-07 | Device type HS-FS default, GP by property; HS-SE deferred | GP only; HS-SE with keys | Matches current TQ boards; catches corrupt/wrong images |
| 2026-12-07 | All cores execute: A53×2, R5F×4, M4F, all PRU cores | Boot R5F only; PRU stubbed | User requirement: validate remoteproc, RPMsg and ICSSG firmware too |
| 2026-12-07 | PRU as an interpreter inside the ICSSG model, stepped in virtual time | Separate PRU co-simulation process | A QEMU binary can't mix CPU architectures; interpreter is simple and deterministic |
| 2026-12-07 | Whole memory map present; STKa64xxL-DT blocks functional; rest log-stubs | Full TRM; minimal Linux set | Effort follows the reference board; unmodeled access always visible |
| 2026-12-07 | `am64x-bare` test machine in this repo | Model TI SK-AM64B; qtest only | Tests the SoC without board semantics leaking in |
| 2026-12-07 | STKa64xxL board in a separate repo | Same repo | User choice; makes the connection-point interface a versioned public API |
| 2026-12-07 | readable-code style (Allman + Doxygen) in our sources; QEMU style only in glue | QEMU style | No upstreaming planned |
| 2026-12-07 | MTTCG by default; deterministic `-icount` + record/replay mode supported | Always deterministic; fast only | Fast CI with exact reproduction of failures |
| 2026-12-07 | Reference: TQ meta-tq primary, mainline secondary | TI Processor SDK; mainline only | Target product BSP plus upstream driver behaviour |
| 2026-12-07 | Linux x86_64 hosts; OCI container + source build | Source only; also Windows/macOS | Workstations and CI only |
| 2026-12-07 | Model sources GPL-2.0-or-later; docs/tests/scripts MIT | MIT everywhere | Models are derived from and linked into GPL-2.0 QEMU (to be confirmed by a licensing expert) |
| 2026-12-07 | DDRSS modeled so SPL DDR init and training complete successfully | Skip DDR init via special SPL | Keeps SPL unmodified (delegated) |
| 2026-12-07 | Register data hand-written from the TRM, each model citing its TRM section | Generate from TI CSL headers | Simplest; revisit if register count makes this error-prone (delegated) |
| 2026-12-07 | CI on GitHub Actions | Other CI | Easy to change (delegated) |
| 2026-12-07 | CI checks the repo out with plain `git` (`git init --object-format=sha256`, shallow fetch of `$GITHUB_SHA`, token passed per command) instead of `actions/checkout` | `actions/checkout` | `actions/checkout` initialises a SHA-1 repository and can't fetch this SHA-256 one (delegated) |
| 2026-12-07 | QEMU pinned by `qemu.lock` (URL, tag, commit); `make fetch-qemu` clones it into git-ignored `qemu/` and stops if the tag doesn't resolve to the pinned commit. Replaces the submodule; the rest of that decision stands | Convert this repo to SHA-1 and keep the submodule | Superseded 2026-12-07 (M2) by `sources.lock` below; the pinning rule is unchanged |
| 2026-12-07 | Pin QEMU v11.1.4 and mainline Linux v7.3.8 / BusyBox 1.37.0 for the test guest | Newer release candidates | Latest stable releases at M1 (delegated) |
| 2026-12-07 | Glue = 6-line QEMU patch entering `hw/external/` + generated include files and symlinks | Meson option listing external trees | No change to QEMU's option plumbing; downstream repos stack trees by listing them (delegated) |
| 2026-12-07 | SoC state is private; boards use `qdev_new`, properties and `ti_am64x_boot_cpu()` only | Public struct embedded in the board | Enforces the connection-point boundary in the compiler (delegated) |
| 2026-12-07 | TIFS model is generic K3; AM64x host/thread and clock tables live in the SoC | AM64x-specific firmware model | Same model can serve other K3 SoCs; SoC facts stay in one place (delegated) |
| 2026-12-07 | Unknown clocks and devices are NAKed and logged, not invented | Accept any clock with a default rate | Unmodeled dependencies show up in logs instead of silently passing (delegated) |
| 2026-12-07 | Until TF-A runs (M3), direct kernel boot uses QEMU's built-in PSCI over SMC | Model PSCI in the SoC | Temporary; TF-A provides PSCI on real systems (delegated) |
| 2026-12-07 | Memory map table generated from Linux dtsi by a committed script | Hand-written table | Avoids transcription errors; regenerated when the reference kernel moves (delegated) |
| 2026-12-07 | Test devicetree describes only modeled blocks, with stock compatibles and IDs | Include Linux k3-am642.dtsi | Full dtsi probes dozens of unmodeled blocks; AC-2 needs a clean log. Revisit when coverage reaches the board DT (M5) (delegated) |
| 2026-12-07 | Register tests use a small qtest client in Python (pytest), not QEMU's C libqtest | C qtests built inside QEMU's tree | Keeps tests out of the QEMU tree; one test language for qtest and boot tests (delegated) |
| 2026-12-07 | Build and tests run in a Debian trixie container via `make` | Host toolchains | Reproducible on any Linux host and in CI; also the base of the M8 release image (delegated) |
| 2026-12-07 | All third-party sources pinned in one `sources.lock`: git sources (QEMU, U-Boot) as URL + tag + commit, fetched by `scripts/fetch-git.sh`, which stops if the tag doesn't resolve to the pinned commit; tarballs (Linux, BusyBox) as version + SHA-256 | `qemu.lock` plus versions inside `build-guest.sh` | One place per pin; U-Boot needs the same git pinning as QEMU. A board repo reads the same file (delegated) |
| 2026-12-07 | MMCSD hosts are our own SDHCI 3.00 model, not QEMU's `sdhci` | Wrap QEMU's SDHCI and work around it; patch QEMU's `sdhci.c` in `glue/` | QEMU's SDHCI ignores Auto-CMD23 (Linux eMMC multi-block reads fail) and continues ADMA from an always-due main-loop timer that keeps the vCPU off the device for seconds (random U-Boot command timeouts). User choice |
| 2026-12-07 | MMC commands and their ADMA2 data run to completion inside the guest's `COMMAND` write | Timer-paced transfers | No lock starvation; deterministic under `-icount`. A large read stalls the issuing core for its duration, as a slow card would (delegated) |
| 2026-12-07 | MMCSD reports ADMA2 (32/64-bit), high speed, 3.3 V only: no SDMA, PIO data, UHS, 1.8 V or command queueing (CQHCI left on the logging stub) | Model SDMA and PIO too | The reference drivers use ADMA2 when offered; QEMU's cards don't model voltage switching. Revisit if a driver needs one of them (delegated) |
| 2026-12-07 | U-Boot proper for the test guest: stock `am64x_evm_a53_defconfig` with `am64x-bare.dtb` appended as its only control devicetree (`MULTI_DTB_FIT`, `BINMAN_FDT` off); only `u-boot-nodtb.bin` is built | Use the EVM devicetree and model EVM board parts (EEPROM, I2C expanders) | Superseded 2026-12-08 (M3) by the in-tree devicetree + binman decision below; still no EVM devicetree. Extends the "test devicetree describes only modeled blocks" decision to U-Boot; EVM parts belong to no board here (delegated) |
| 2026-12-07 | `am64x-bare` starts U-Boot proper as TF-A would (`bl33=`): A53 core0 in non-secure EL2 at the load address, QEMU PSCI over SMC | Wait for TF-A (M3) | Lets M2 validate U-Boot from media now; replaced by the real TF-A hand-over in M3 (delegated) |
| 2026-12-07 | Test SD image: MBR with a FAT boot partition (extlinux menu, `Image`, DTB) and an ext4 rootfs found by `PARTUUID`; root logs in without a password | GPT; root by device name | Same image boots from SD or after being copied to eMMC; the test image never leaves CI or a workstation (delegated) |
| 2026-12-07 | `device-type` is reported through the security manager's `SYS_STATUS` (0x4423_4100), owned by the TIFS model | A separate SoC register block | U-Boot's K3 code reads it to tell GP from HS; the security subsystem is what TIFS models (delegated) |
| 2026-12-07 | The test devicetree takes the reference board's MMC properties (`ti,driver-strength-ohm`, `disable-wp`, `no-sd`/`no-sdio`/`no-mmc`); the SD slot uses the host's card detect, not a GPIO | Reference card-detect GPIO | No GPIO model yet; the drivers require the driver-strength property on the 8-bit host (delegated) |
| 2026-12-08 | Test U-Boot (A53 SPL and U-Boot proper) is built with `am64x-bare.dts` and a U-Boot-only `am64x-bare-u-boot.dtsi` (bootph tags, binman images from TI's `ti_spl`/`u_boot` templates) copied into the fetched U-Boot tree; binman packages `tispl.bin`, `u-boot.img` and `u-boot.bin` | Keep `u-boot-nodtb.bin` + appended DTB and package with our own `.its` + `mkimage`; build stock EVM images | Exercises TI's real packaging with no U-Boot code change; the same files can be signed in M4. Replaces the M2 U-Boot build row. User choice |
| 2026-12-08 | `am64x-bare` enters at `tispl.bin` (`tispl=`): a host-side FIT loader stands in for the R5 SPL; the A53 SPL then loads `u-boot.img` from the media `boot-mode` selects. AC-4 reads "`tispl.bin` is the entry; everything after it comes from SD/eMMC" | Machine reads `tispl.bin` from the SD's FAT/eMMC itself; separate images through `-device loader` | No R5 until M4; uses the real `tispl.bin`; stays as a fast entry point after M4, like `-kernel` and `bl33=`. User choice |
| 2026-12-08 | Signed images wait for M4: M3 boots the unsigned `tispl.bin`/`u-boot.img` on HS-FS and GP; `PROC_AUTH_BOOT_IMAGE` stays NAKed; the loader refuses a signed `tispl.bin` | Write the X.509 parser and SHA-512 check now, shared by TIFS and the ROM | AC-4 doesn't need signatures; one parser, written and fuzzed with the ROM model (AC-5). User choice |
| 2026-12-08 | Virtual HUK: `SA2UL_GET_DKEK` = HMAC-SHA256(fixed model key, label length, context length, label, context); TRNG output from QEMU's guest RNG | `huk-seed` SoC property; NAK the request | Deterministic and replay-safe, OP-TEE storage survives restarts; nothing in the model is secret anyway. Accepted risk below. User choice |
| 2026-12-08 | TF-A v2.16.0 and OP-TEE 4.11.0 pinned as git sources in `sources.lock`; TF-A built `PLAT=k3 TARGET_BOARD=lite SPD=opteed`, OP-TEE `PLATFORM=k3-am64x` with 64-bit TAs only | Older LTS tags | Latest stable tags at M3; the configurations TI documents for AM64x (delegated) |
| 2026-12-08 | The machine writes the GTC's CNTFID0 (200 MHz) and CNTCR (EN, HDBG) through the system bus after each reset, as the R5 SPL's `ti_k3_arm64_rproc` does; the machine's `reset` hook runs after the devices' reset so the values stay | A SoC interface function; GTC enabled at reset | No new interface; GTC reset values stay those of silicon (delegated) |
| 2026-12-08 | Secure hosts (TF-A 10, OP-TEE 11) are flagged in the SoC's host table; their messages carry the 4-byte secure header, removed before dispatch and added to responses (checksum 0) | Separate message handlers per host type | Handlers stay host-agnostic; neither client checks the checksum (delegated) |
| 2026-12-08 | A processor's device switched off stops its core only when the core halts in WFI (polled every 10 µs of virtual time); switched on, the core starts at the boot vector in EL3 | Stop the core at once | TF-A switches a core off from that core and still updates its PSCI state before WFI; stopping it at once broke CPU hotplug (delegated) |
| 2026-12-08 | TI-SCI firewall settings are recorded and reported back but not enforced; secure-proxy threads aren't restricted to secure masters | Enforce firewalls on the bus | Nothing in the reference software depends on isolation yet; revisit when a test needs it (delegated) |
| 2026-12-08 | The GIC has security extensions; the `bl33=` entry, which skips TF-A, moves every interrupt to the non-secure group through QEMU's ARM Linux boot interface, as `-kernel` already does | GIC without security (DS=1) | TF-A and OP-TEE need secure interrupt groups as on the GIC-500 (delegated) |
| 2026-12-08 | The test devicetree reserves OP-TEE's memory (0x9E80_0000, 24 MiB) as the reference board does | Rely on U-Boot's fixups | U-Boot's K3 fixup only touches its own control devicetree; the reference board DT carries the node (delegated) |
| 2026-12-08 | `-kernel` and `bl33=` keep QEMU's built-in PSCI; only `tispl=` uses TF-A's | TF-A for every entry | Those entries skip TF-A on purpose (delegated) |
| 2026-12-08 | The eMMC boot test places `u-boot.img` raw in the user area (sector 0x1800), where the A53 SPL reads it while the eMMC's boot partitions aren't enabled | Boot partition 0, as TI documents | TI's layout puts `u-boot.img` at 3 MiB of boot0, past the end of the machine's 4 MiB boot partitions; revisit the size with the ROM in M4 (delegated) |

## Assumptions

| Assumption | Basis | Revisit when |
| --- | --- | --- |
| Full reference boot (ROM → login) < 5 min on 4-core runner | QEMU boots arm64 Linux in well under a minute; SPL/U-Boot stages add little; PRU idle until started | A boot run exceeds it |
| ICSSG Ethernet with 12 PRU cores running slows virtual time by ~10–50× | 12 cores × 250 MHz = 3 G instr/s of virtual time vs ~100–300 M instr/s for a C interpreter | AC-8 tests time out; then consider a faster PRU engine |
| TIFS behaviour can be derived from public TI-SCI documentation and open-source clients (Linux, U-Boot, TF-A) | TI-SCI protocol is publicly documented | A BSP relies on undocumented TIFS behaviour |
| TQMa64xxL ships HS-FS silicon | TQ BSP builds HS-FS `tiboot3` | TQ changes silicon variant |
| QEMU's Cortex-R5F and Cortex-M4 models are adequate for TI firmware | Used by Xilinx ZynqMP and Cortex-M machines | Firmware hits missing features (e.g. MPU or FPU gaps) |
| MMCSD clocks: VBUS 250 MHz, XIN 200 MHz (the default parent of the XIN mux has the same rate); the second mux parent's rate is unknown and is NAKed | TRM default clocking; TI-SCI clock lists give IDs, not rates | A driver needs the second parent, or the reference BSP programs other rates |
| MMCSD capability and version values (base clock 200 MHz, timeout clock 50 MHz, spec 3.00, vendor version 0) aren't the silicon's exact register values | Chosen to match the clocks and features modeled | A driver behaves differently on silicon because of them |
| Reading the SD/eMMC card runs at ~9 MB/s in QEMU (card model moves one byte per call); a 32 MiB U-Boot read stalls the core ~4 s | Measured with U-Boot `mmc read` | Boot time approaches the AC-10 budget |
| The SA2UL firewall (35) has at least 4 regions; OP-TEE uses 0 and 3 | OP-TEE `plat-k3` uses region 3 for the TRNG; the silicon's count isn't public | A client uses a higher region |
| JTAG_DEVICE_ID reports speed grade K with its other fields 0; JTAG_ID is an AM64x SR2.0 | U-Boot reads only the speed grade; TQ BSP targets SR2.0 | Software reads other JTAG_DEVICE_ID fields or needs SR1.0 |
| `tispl.bin` to U-Boot proper takes ~10 s and to Linux login ~35 s on a workstation | Measured with the test guest | AC-10 budget gets tight |

## Risks

- **TIFS behaviour gaps:** undocumented TIFS behaviour may block a BSP stage. Mitigation: NAK and
  log every unknown message; compare traces with real hardware logs when available.
- **DMA complexity:** K3 DMA (BCDMA/PKTDMA, rings, PSI-L) is needed by CPSW, OSPI, ICSSG and is
  large. Mitigation: model it once, shared by all consumers, with its own qtest suite.
- **PRU performance:** see assumptions.
- **QEMU internal API churn:** QEMU's internal APIs change between releases. Mitigation: pin QEMU,
  bump deliberately with the full acceptance suite.
- **Licensing of TRM-derived data:** to be checked by someone qualified.

## Security

### Standards used

| Standard | Edition | Checked | Source | Notes |
| --- | --- | --- | --- | --- |
| SEI CERT C Coding Standard | current web edition | 2026-12-07 (general knowledge, not re-read) | wiki.sei.cmu.edu | Applies to all model code, especially parsers of guest data |
| OpenSSF Scorecard / SLSA (build provenance) | v1.x | 2026-12-07 (general knowledge, not re-read) | openssf.org, slsa.dev | Applies to the container image and release builds |
| QEMU security process (virtualization vs non-virtualization use) | current | 2026-12-07 (general knowledge, not re-read) | qemu.org/docs | TCG-only emulation of untrusted guests is not a QEMU security boundary; we run unprivileged |

### Threat model

Assets: the developer's/CI host (files, credentials, network), CI results integrity.
Actors: a malicious or buggy guest image (e.g. a compromised build), anyone able to reach the
control sockets.

| Asset | Threat | Trust boundary | Mitigation |
| --- | --- | --- | --- |
| Host | Guest data crafted to exploit a model (buffer overflow in ROM X.509 parser, TI-SCI decoder, DMA descriptors) | TB1 | Bounds-check every guest-supplied length/address (TI-SCI: fixed 60-byte messages, device IDs range-checked; secure proxy: thread index derived from bounded MMIO offset; MMCSD: transfer length bounded by block size × count, fixed-size descriptor and data buffers); CERT C; fuzz ROM parser and TI-SCI decoder (M4); run unprivileged / in container |
| Host | Guest DMA reads/writes outside guest memory | TB1 | All DMA through QEMU address-space APIs, never raw host pointers |
| Host | Crafted `tispl.bin` given to `tispl=` (FIT parsed on the host) | TB1 | File at most 32 MiB; `fdt_check_full` on the FIT and on the devicetree (copied to an aligned buffer); every image's data range checked against the file, every load range against MSRAM or DDR, all before anything is loaded; compressed and signed images refused; tested with malformed files |
| Host | TI-SCI requests from secure hosts with oversized fields (DKEK label/context, firewall permission count, processor IDs) | TB1 | Lengths and counts checked against the fixed message layout before use; replies built in a buffer that leaves room for the secure header |
| Host | Guest descriptor chain that never ends (e.g. an ADMA2 link to itself) hangs QEMU while it holds the big lock | TB1 | MMCSD reads at most 65,536 descriptors per command, then raises an ADMA error |
| Host | Control socket used by another local user or network peer | TB2 | Unix sockets with user-only permissions or 127.0.0.1; never listen on external interfaces by default |
| Host network | Guest attacks the host LAN | TB3 | User-mode networking by default; tap/bridge only when explicitly configured |
| CI results | Nondeterminism hides or fakes failures | — | Deterministic mode; failures reproduced with record/replay |
| Releases | Tampered container image | — | Signed images built in CI with keyless (OIDC) signing; SBOM published |

### Accepted risks

| Risk | Reason | Accepted by and date | Revisit when |
| --- | --- | --- | --- |
| HS-SE signature enforcement not emulated | Not needed for HS-FS validation | User, 2026-12-07 | Secure-boot validation becomes a requirement |
| OP-TEE's hardware unique key and randomness aren't secret in the model: DKEK is a fixed function of label and context, TRNG output comes from QEMU's guest RNG (reproducible with `-seed`). Data OP-TEE stores in the model isn't confidential; don't put real secrets in it | An emulator has no device secret; determinism is required for record/replay (AC-9) | User, 2026-12-08 | The model is used to protect real secrets |

## Lifecycle

| Area | Plan |
| --- | --- |
| Upgrades and rollback | Releases are git tags + signed container images; users pin a tag and roll back by pinning the previous one. QEMU bumps happen on a branch and merge only with a full acceptance run |
| Patching and rotation | Watch QEMU security advisories and stable releases; rebase onto QEMU stable point releases within 30 days. No long-lived secrets: image signing uses CI OIDC keyless signing |
| Support period | Latest release only, until a board repo needs more |
| Diagnostics | QEMU `-d guest_errors,unimp`: stub accesses with block name and offset, unsupported TI-SCI messages and unknown clocks, guest register misuse. Trace events per model added when a model needs them. Version string in `-version` and QMP `query-version` |
| Developer mode | gdbstub, qtest and verbose tracing are opt-in command-line flags; shipped runner scripts and container defaults leave them off |
| Vulnerability reporting | `SECURITY.md`: GitHub private security advisories |

## Constraints

- Linux x86_64 hosts; QEMU's build dependencies.
- No TI binary (ROM, TIFS) is executed or distributed.
- Our sources: Allman braces + Doxygen on every function and type; GPL-2.0-or-later SPDX headers.
- The connection-point interface is the only thing a board may use.
