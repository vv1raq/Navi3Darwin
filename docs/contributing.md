# Contributing to Navi3Darwin

Experimental macOS driver for AMD RDNA 3 (Navi 31/32/33) GPUs.

## Prerequisites

- **C tests**: any system with a C compiler (the tests are plain C11, no macOS needed).
- **Rust runtime**: Rust with the stable toolchain (`RUSTUP_TOOLCHAIN=stable cargo test`).
- **DriverKit extension**: Xcode with DriverKit SDK 24.4 (the included `RDNA3Driver.xcodeproj` builds unsigned with `CODE_SIGNING_ALLOWED = NO`; loading it requires a signed provisioning profile).
- **Optional oracles**: [remu](https://github.com/Qazalin/remu) for RDNA3 ISA semantics (built into `build/remu/`) and a software Vulkan ICD (Mesa lavapipe or SwiftShader) for the GPU-less Vulkan compute test. Both skip with a `SKIP` message when unavailable.

The C core has no DriverKit dependencies: it reaches the hardware only through HAL
callbacks, so `make test-c` runs on Linux/WSL.

## Getting started

```bash
git clone https://github.com/vv1raq/Navi3Darwin.git
cd Navi3Darwin
make test        # C tests + remu oracle + Rust tests + software Vulkan test
```

Individual targets:

```bash
make test-c           # host tests of the C code (the TESTS list in the Makefile)
make test-remu        # build/run remu RDNA3 ISA oracle (skips if unavailable)
make test-rust        # cd runtime && cargo test && cargo test --features accel
make test-vulkan-soft # MSL -> SPIR-V -> Vulkan compute on lavapipe/SwiftShader
cd runtime && RUSTUP_TOOLCHAIN=stable cargo test
xcodebuild -project RDNA3Driver.xcodeproj -scheme RDNA3Driver -configuration Debug build
```


Optional layers can be pointed to existing installations using `REMU_LIB=/path/to/libremu.so`
and `NAVI3_SOFTWARE_VK_ICD=/path/to/lvp_icd.json` (or `vk_swiftshader_icd.json`).

## Layout

| Path | Language | Purpose |
|---|---|---|
| `driver/core/` | C | Device probe, BAR lookup, register access, DMA slots, IP discovery, PSP secure-OS boot, firmware parsing, IH, rings, RLC/CP and MES bring-up |
| `driver/smu/` | C | SMU v13 mailbox (read-only probe) |
| `driver/gmc/` | C | Apertures, GART, GPUVM page tables, VMIDs, TLB flush |
| `driver/dcn/` | C | DCN 3.2 boot display readback and scanout move |
| `driver/native/` | C | Kernel half of the RADV Darwin backend (N48N) |
| `driver/dext/` | C++ (.iig) | DriverKit shim: HAL on top of `IOPCIDevice`/`IODMACommand`, plus the `IOUserClient` |
| `common/RDNA3Shared.h` | C | dext <-> user-space ABI, mirrored in `runtime/src/proto.rs` |
| `runtime/` | Rust | IOKit client, PM4 encoder, command-buffer builder, `rdna3ctl` |
| `tests/` | C | Host tests of the C code against mock hardware |
| `tools/` | Python | `gen_gmc_regs.py` regenerates `rdna3_gmc_regs.h` from the Linux headers |
| `RDNA3Driver.xcodeproj/` | Xcode | DriverKit dext target and shared `RDNA3Driver` scheme |

C headers and the shared ABI must stay in sync: the Rust `proto.rs` layout tests
(`gmc_layout_matches_c`, `ip_layouts_match_c`, `psp_layout_matches_c`,
`info_layout_matches_c`, `selectors_match_c`) fail when a struct or selector
number drifts.

## Style

- C: `-std=c11 -Wall -Wextra -Werror`; keep it clean or the build breaks.
- Line endings: LF.
- Commit messages: short, lowercase area prefix, e.g.
  `fw: parse generic firmware images (no SOS)`.

## Adding a test

Add `tests/test_<area>.c` following the existing mock-HAL pattern (see
`tests/test_psp.c`, `tests/test_gmc.c`). Wire it into the `TESTS` list in the
`Makefile`.

Rust integration tests live in `runtime/tests/`: `shader.rs` and `msl_smoke.rs`
cover translation, `remu_oracle.rs` checks RDNA3 ISA semantics on remu, and
`vulkan_soft.rs` runs a compute shader on a software Vulkan ICD.

## Firmware blobs

Firmware blobs are **not** committed. They are read from
[linux-firmware](https://gitlab.com/kernel-firmware/linux-firmware) when a
tester needs them; see [docs/DRIVER.md](DRIVER.md#firmware-catalog).

## To Do

## 1) Basic KEXT bring-up / security / integration
- **KEXT Lifecycle and Fault Tolerance** (`driver/kext/*`): full hardening of the probe/start/stop/fail path (`Open/Close`, teardown of DMA/GART/IH/rings/MES/DCN), handling of partial initialization, and secure recovery after firmware/CP errors.
- **Synchronization**: explicit locking/serialization strategy for IOUserClient calls, interrupt context, ring submit/wait, and N48N calls (currently much relies on the default dispatch queue; N48N has an optional lock).
- **GPU Reset/Recovery**: a real reset path (not just local teardown), restoration of rings/state/clients, and error policies for in-flight submits.
- **Power Management**: handling of sleep/wake, and power-gating/clock-gating interaction (especially with GFXHUB/RLC/SMU/DCN).
- **Logging/Diagnostics**: unified log levels, rate-limiting, and dumps of key registers/states during faults/resets (CP/IH/GPUVM/DCN/PSP/SMU).
- **Bring-up Configuration**: safe/documented boot-args/properties (per-feature gating) and validation of input parameters from userspace.

## 2) PCIe / MMIO / BAR / ReBAR
- **Reliable MMIO/BAR Mapping** (`driver/core`, `driver/kext`): final verification of BAR selection (MMIO vs VRAM vs doorbell) on real hardware, and handling of non-standard layouts. **[HW]**
- **Resizable BAR (actual implementation)** (`driver/core/rdna3_rebar.c`, KEXT HAL): currently, the kext callback only confirms the current BAR0 base and does not relocate BARs; a full-fledged, safe relocate/reassign path is required (or a hard/correct refusal with diagnostics).
- **Doorbell mapping/usage**: a stable/verified BAR2 doorbell path for CP/SDMA/MES/IH RPTR (currently, it remains on MMIO fallback).

## 3) IP discovery / firmware / PSP / SMU
- **IP discovery validation on RDNA3 HW** (`driver/core/rdna3_discovery.c`): verify offsets/VRAM read path/table formats on Navi 31/32/33, handle board-specific deviations. **[HW]**
- **PSP bring-up** (`driver/core/rdna3_psp.c`, `rdna3_fw.c`): verify protocol/registers/SOS addressing (`fb_start + offset`), secure selection of VRAM scratch area, error/timeout/retry handling, support for all required firmware packages.
- **Loading beyond SOS**: implement a full pipeline for GC/SDMA/VCN/SMU/MES firmware (currently, loading/application does not cover the entire stack; some paths are bringup-specific).
- **SMU v13** (`driver/smu/rdna3_smu.c`): verify message IDs/offsets/HW responses, extend read-only requests if necessary, implement protection against mailbox race conditions.
- **Firmware catalog** (`rdna3_fw.c`): cross-reference PCI ID <-> IP/firmware versions against actual cards, add missing SKUs/variants, improve mismatch diagnostics.

## 4) GMC / VRAM / GPUVM
- **GMC init on HW** (`driver/gmc/rdna3_gmc.c`): verify gfxhub/mmhub sequence for GC 11.0.0/11.0.2/11.0.3, behavior during powered-off hub, TLB flush timings. **[HW]**
- **Secure scratch/default page**: remove or parameterize the risky default use of the VRAM page "64MB below the end of VRAM"; reserve via allocator or a known safe region.
- **VRAM allocator** (`driver/gmc/rdna3_vram.c`): full placement policies (visible/VRAM domain), fragmentation, allocation/defragmentation, reserved range accounting, limits/statistics.
- **GPUVM** (`driver/gmc/rdna3_vm.c`): full VM lifecycle (create/destroy/resize), context/VMID protection, fault handling hooks, range/VMID invalidation, proper hardware support for sparse/PRT.
- **DMA/coherency**: explicit ownership/cache/coherency model for page tables/ring/writeback/firmware buffers on the target platform.

## 5) GC/CP rings / command submission
- **GC 11 bring-up CP** (`driver/core/rdna3_gfx.c`): bring RLC/PFP/ME/MEC (RS64) loading to a working state, CP startup, `CP_RB_ACTIVE`, doorbell/wptr/rptr. **[HW]**
- **RLC/firmware gaps**: implementation of clear-state buffer (`RLC_CSIB_*`), v2.4+ extras (tap delays/second RLC, etc.), correct power/clock gating sequence.
- **Ring backend** (`driver/core/rdna3_ring.c`, gfx/sdma emit): reliable submit/wrap/fence/writeback, backpressure, timeout/recovery, packet size/alignment validation.
- **SDMA** (`driver/core/rdna3_sdma.c`): full initialization/queues/doorbell/fence/IRQ path (currently partial support, N48N primarily uses the SDMA0 path).
- **Compute queues (MEC)**: MEC pipes/queues startup (MEC is currently left halted), queue contexts/descriptors, synchronization.
- **PM4/packet layer (runtime)** (`runtime/src/pm4.rs`, `cmdbuf.rs`): expanding the packet set for real-time render/compute (currently a basic set), validation, and support for required sync/fence/indirect scenarios.

## 6) MES
- **MES HW bring-up** (`driver/core/rdna3_mes.c`): register/sequence verification on real GC 11.x, boot/submission error handling. **[HW]**
- **KIQ/pipe1 API**: a separate packet submission path via the KIQ ring (KIQ boot exists, but the submission API is missing).
- **SET_HW_RESOURCES_1 gating**: proper gating based on firmware version/capabilities, rather than just timeout/submission error.
- **MES Logs**: interrupt-driven/async log reading and parsing (currently only buffer alloc/program/readback).
- **Queue lifecycle**: a full userspace-facing lifecycle (create/map/unmap/destroy/suspend/resume) tied to the process/VMID; integration into N48N/IOUserClient.
- **Queue security**: ownership/pasid/vmid enforcement, resource cleanup upon client/process closure.

## 7) Interrupts (IH)
- **IH implementation on HW** (`driver/core/rdna3_ih.c`, `driver/kext/*`): MSI/MSI-X verification, ring0/ring1, and overflow/retry behavior testing on real hardware. **[HW]**
- **Retry CAM / page fault replay**: full software handling of retry CAM (currently only minimal ack/clear).
- **MMHUB fault status**: reading/clearing MMHUB L2 fault-status (GFXHUB is currently better covered).
- **Doorbell RPTR mode**: full support for doorbell RPTR with valid BAR2 mapping (safe fallback to MMIO).
- **Source-based recovery**: queue-specific recovery for SDMA/MES/CP (currently mostly counting/dispatch).
- **Userspace notify/wakeup API**: stable event contract (EOP/fault/reset) and backpressure during floods.

## 8) Display / DCN 3.2 / WSI
- **Full DCN cold bring-up** (`driver/dcn/*`): DIO/PHY/MPC/DMUB messaging, HDMI/DP PHY programming, clocks/power gating, and correct modeset on real hardware. **[HW]**
- **Scanout/modeset atomicity**: vblank-synced flip, tearing elimination, robust page-flip state machine, and error/timeout handling.
- **Outputs/connections**: hotplug/HPD IRQ (not just polling), multi-output routing, MST (if required), and EDID overrides/quirks.
- **Cursor/planes/formats**: cursor, additional planes, format conversions/tiling/DCC paths (where applicable).
- **Integration with userspace scanout**: link the N48N/Metal/Vulkan present path with actual DCN programming (currently scanout/WSI in N48N is largely software-tracked/unsupported).

## 9) N48N / RADV backend (kernel + ABI)
- **Unimplemented ABI selectors** (`driver/native/rdna3_n48n.c`, contract in `navi48_native_abi.h`): implement missing selectors (the code contains `unsupported_selector()` for uncovered paths; scanout/DAL/mode/metal-nub/instance-2 scanout, etc., are currently unsupported).
- **Submit routing/packets**: add VCN packet wrapping/queue support (currently VCN queue IDs are validated, but wrapping is not implemented), expand SDMA/compute coverage.
- **Synchronization/waiting**: full seq/fence/wait semantics, timeouts, cancellation, and correct ring/engine binding.
- **Host import/BO lifecycle** (`BoImportHost`): finalize ownership/lifecycle/limits/edge-cases, support for scattered pages, and pin/unpin error handling.
- **Scanout selectors (9..14, 22..26, etc., per ABI)**: actual implementation of acquire/register/present/status/release/instance-2 paths (currently stubs/unsupported in the portable core).
- **Mode/Metal nub/accel selectors (15..20, etc.)**: implement or formally restrict according to the chosen product path; synchronize ABI minor/feature flags.
- **Client permissions/roles**: APP/privileged client model (if ABI compatibility is required), selector restrictions, and access auditing.
- **Mesa/RADV integration**: complete and debug compatibility with patches (`mesa-patches/*`), ensure a working userspace stack on macOS. **[HW]**

## 10) User-mode runtime (Rust) / IOUserClient API
- **macOS IOKit client** (`runtime/src/sys.rs`, `device.rs`): verify/complete real interop (connect/map/memory types/async notifications), error/timeout handling.
- **Protocol/ABI evolution** (`common/RDNA3Shared.h`, `runtime/src/proto.rs`): versioning, strict validation of sizes/fields, backward compatibility.
- **Control commands** (`rdna3ctl`): commands for diagnostics/bring-up scenarios (wait/fence/reset/dump/queue stats), safe defaults.
- **Tracing/dumps**: recording PM4/submit/firmware metadata for HW debugging.

## 11) Shader pipeline (MSL/AIR -> SPIR-V) and graphics bridge
- **MSL compiler** (`runtime/src/shader/msl.rs`): close the gaps to reach a practically usable Metal subset (completeness of types/stdlib/attributes, control-flow cases, edge cases), improve diagnostics.
- **AIR/LLVM IR translator** (`runtime/src/shader/air.rs`, `ir.rs`, `emit.rs`): expand beyond the minimal subset (stage I/O, textures/samplers/images, atomics/barriers, builtins, threadgroup, argument buffers/metadata, etc.) or explicitly define the supported contract.
- **Binary metallib path** (`runtime/src/metal/mod.rs`): reliable loading of Apple metallib/AIR (currently best-effort extraction; many formats are rejected).
- **Vulkan/MoltenVK/RADV path** (`runtime/src/vulkan.rs`, `runtime/src/metal/*`): end-to-end execution on the real stack, feature negotiation, formats, sync, driver errors.
- **Argument buffers / descriptors**: full support for Metal argument buffer ABI / descriptor indexing (currently Tier 2 materialization).
- **Indirect command buffers**: extend ICB/indirect feature support to the required level (currently limited to CPU-side encoding + Vulkan indirect execution).
- **WSI/present**: stable zero-copy IOSurface import/present (when available), fallback paths, display synchronization.
- **Unsupported features**: RT/mesh/tile — either implement via available Vulkan extensions (including feature gating) or leave as explicitly unsupported with a unified API contract.

## 12) Testing, CI, Validation, Release
- **HW validation matrix** (code + test plans): smoke/bring-up tests for Navi 31/32/33 (PSP, GMC, SMU, ring, IH, DCN, N48N submit/present).
- **Automated tests**: expand C mock tests to include fault/recovery/race cases; Rust tests for ABI/submit/shader edge cases; runtime<->kext integration tests on macOS.
- **Fuzz/negative tests**: firmware parsers/IP-discovery/ABI/command packets/IB/host import.
- **Build/Packaging**: reproducible build of KEXT + runtime + metal plugin bundle, signing/notarization/installation (dev/prod profiles), deployment scripts.
- **Actual support documentation**: a matrix of supported GPUs/features/limitations, to be updated with every implemented code step.

## Documentation

- [docs/DRIVER.md](DRIVER.md) — architecture, register/protocol notes, bring-up order.
- [docs/security.md](security.md) — scope and safety rules for this driver.

## Hardware bring-up

The driver only initializes hardware when the `RDNA3Bringup` property in
`driver/dext/Info.plist` is set. Report issues with the card model/PCI ID, macOS
version, and `rdna3ctl` output.
