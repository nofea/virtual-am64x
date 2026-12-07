# Architecture: virtual-am64x

Status: Approved · Last updated: 2026-12-07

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
| QEMU | `qemu/` (git submodule) | Emulator base | C | CPUs (TCG), block layer, chardevs, netdevs, timers, qtest |
| Build glue | `glue/` (patch applied to `qemu/`) | Build hook | meson/Kconfig | Adds external source trees to QEMU's build; stackable so a board repo can add its own |
| SoC container | `src/soc/` | QOM device `ti-am64x` | C | Creates cores, memory map, peripherals; exposes the connection-point interface |
| Core clusters | `src/soc/cpu/` | QOM devices | C | A53 cluster + GICv3; R5FSS0/1 (lockstep/split mode, TCMs, VIM); M4F with its memories |
| ROM model | `src/soc/boot/` | QOM device | C | Reads boot-mode pins; loads and checks `tiboot3.bin`; starts R5 SPL; UART/peripheral boot later |
| TIFS / TI-SCI model | `src/soc/sysfw/` | QOM device | C | Secure proxy + message parser; resource manager (board config), PM (devices, clocks), processor control, security services, firewalls as needed |
| Interconnect | `src/soc/` | Memory regions | C | Address map, interrupt routers, interrupt aggregators, PSI-L, DMA (BCDMA/PKTDMA) |
| Peripheral models | `src/soc/periph/` | QOM devices | C | One model per IP block (reusing QEMU's models where the IP matches, e.g. 8250/16550) |
| ICSSG + PRU | `src/soc/icssg/` | QOM device | C | ICSSG memories, INTC, MII_RT/MDIO; PRU/RTU/TX_PRU instruction interpreter stepped in virtual time |
| Logging stub | `src/soc/` | QOM device | C | Fills every unmodeled block; logs each access with block name and offset |
| `am64x-bare` machine | `src/machine/` | QEMU machine | C | SoC + DDR + one SD slot + UART console; test host |
| Tests | `tests/` | qtest + pytest | C, Python | Register-level tests; boot tests driving QEMU over serial/QMP; minimal `am64x-bare` devicetree |
| Container | `container/` | OCI image | Containerfile | Built QEMU + runner script |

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

## Data flow

**Cold boot from media (target, M4):** the machine resets the SoC → the ROM model samples
`boot-mode`, reads `tiboot3.bin` from the selected device (SD/eMMC boot partition/OSPI), parses
the X.509 certificate, checks hashes (HS-FS) and copies the R5 SPL into MSRAM → R5FSS0 core0
starts → R5 SPL talks TI-SCI to the TIFS model through the secure proxy (board config, clocks,
DDR init against the DDRSS model) → loads `tispl.bin`, asks TIFS to start A53 core0 → TF-A,
OP-TEE, A53 SPL → U-Boot proper → kernel + DT → rootfs.

**Earlier entry points:** direct kernel boot (M1) and starting at `tispl.bin` (M3) reuse the same
SoC; the machine pre-loads images and places cores in the state the previous stage would leave.

**TI-SCI request:** guest writes a message into a secure-proxy thread → model decodes header
(type, host, sequence) → handler for that message type updates model state (device power, clock
rate, processor state, IRQ route) → response written to the paired thread, interrupt raised.
Unsupported messages are NAKed and logged (`LOG_UNIMP`).

**Flashing:** writes from the guest go through the MMC/OSPI models into QEMU block devices backed
by image files, so they persist across runs.

## Key decisions

| Date | Decision | Alternatives | Why |
| --- | --- | --- | --- |
| 2026-12-07 | Run unmodified firmware: instruction-accurate CPUs, register-accurate peripherals | TLM co-design model; behavioural mock; cycle-accurate | Goal is BSP + application validation; needs real binaries, not timing |
| 2026-12-07 | Build on QEMU | Renode; SystemC/TLM; from scratch | Fastest Linux boot for CI; native SoC-device + machine split; A53/R5/M4 already emulated |
| 2026-12-07 | This repo holds our sources + docs + tests; QEMU is a pinned submodule; small stackable glue patch | Full QEMU fork; patch series | Keeps our code separate; cheap QEMU bumps; board repo can stack its own sources |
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

## Assumptions

| Assumption | Basis | Revisit when |
| --- | --- | --- |
| Full reference boot (ROM → login) < 5 min on 4-core runner | QEMU boots arm64 Linux in well under a minute; SPL/U-Boot stages add little; PRU idle until started | A boot run exceeds it |
| ICSSG Ethernet with 12 PRU cores running slows virtual time by ~10–50× | 12 cores × 250 MHz = 3 G instr/s of virtual time vs ~100–300 M instr/s for a C interpreter | AC-8 tests time out; then consider a faster PRU engine |
| TIFS behaviour can be derived from public TI-SCI documentation and open-source clients (Linux, U-Boot, TF-A) | TI-SCI protocol is publicly documented | A BSP relies on undocumented TIFS behaviour |
| TQMa64xxL ships HS-FS silicon | TQ BSP builds HS-FS `tiboot3` | TQ changes silicon variant |
| QEMU's Cortex-R5F and Cortex-M4 models are adequate for TI firmware | Used by Xilinx ZynqMP and Cortex-M machines | Firmware hits missing features (e.g. MPU or FPU gaps) |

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
| Host | Guest data crafted to exploit a model (buffer overflow in ROM X.509 parser, TI-SCI decoder, DMA descriptors) | TB1 | Bounds-check every guest-supplied length/address; CERT C; fuzz ROM parser and TI-SCI decoder; run unprivileged / in container |
| Host | Guest DMA reads/writes outside guest memory | TB1 | All DMA through QEMU address-space APIs, never raw host pointers |
| Host | Control socket used by another local user or network peer | TB2 | Unix sockets with user-only permissions or 127.0.0.1; never listen on external interfaces by default |
| Host network | Guest attacks the host LAN | TB3 | User-mode networking by default; tap/bridge only when explicitly configured |
| CI results | Nondeterminism hides or fakes failures | — | Deterministic mode; failures reproduced with record/replay |
| Releases | Tampered container image | — | Signed images built in CI with keyless (OIDC) signing; SBOM published |

### Accepted risks

| Risk | Reason | Accepted by and date | Revisit when |
| --- | --- | --- | --- |
| HS-SE signature enforcement not emulated | Not needed for HS-FS validation | User, 2026-12-07 | Secure-boot validation becomes a requirement |

## Lifecycle

| Area | Plan |
| --- | --- |
| Upgrades and rollback | Releases are git tags + signed container images; users pin a tag and roll back by pinning the previous one. QEMU bumps happen on a branch and merge only with a full acceptance run |
| Patching and rotation | Watch QEMU security advisories and stable releases; rebase onto QEMU stable point releases within 30 days. No long-lived secrets: image signing uses CI OIDC keyless signing |
| Support period | Latest release only, until a board repo needs more |
| Diagnostics | QEMU `-d guest_errors,unimp`, trace events per model (`ti_am64x_*`), stub access log, TI-SCI message log, version string in `-version` and in QMP `query-version` |
| Developer mode | gdbstub, qtest and verbose tracing are opt-in command-line flags; shipped runner scripts and container defaults leave them off |
| Vulnerability reporting | `SECURITY.md` with a private reporting channel (added at M1) |

## Constraints

- Linux x86_64 hosts; QEMU's build dependencies.
- No TI binary (ROM, TIFS) is executed or distributed.
- Our sources: Allman braces + Doxygen on every function and type; GPL-2.0-or-later SPDX headers.
- The connection-point interface is the only thing a board may use.
