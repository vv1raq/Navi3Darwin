# Navi3Darwin

Experimental macOS driver for AMD RDNA 3 (Navi 3x) GPUs.

**Main device: AMD RX 7800 XT**

**Current version: 0.0.1e (pre-alpha, experimental).**

## Overview

Navi3Darwin is an independent, from-scratch driver project targeting AMD Radeon RX 7000 series GPUs (Navi 31/32/33) on macOS. It does not depend on, fork from, or reuse code from any existing third-party macOS GPU driver project.

Apple's native AMD driver stack ends at RDNA 2 (Navi 2x); RDNA 3 devices are not recognized or initialized by `AMDRadeonX6000`. This project implements its own kernel-mode and user-mode components to bring up RDNA 3 hardware on macOS.

## Project status

**Pre-alpha: the core driver logic is implemented and host-tested; hardware validation is the next milestone.**

| Area | State |
|---|---|
| PCI attach, IP discovery, read-only default | Implemented, mock-tested |
| PSP, SMU, GMC/GPUVM, interrupts | Implemented to varying degrees, bring-up gated |
| GFX, MES, SDMA, rings | Implemented to varying degrees, bring-up gated |
| DCN 3.2 display | Partial, bring-up gated |
| Vulkan/Metal runtime, MSL compiler | Partial (subset) |

Tests (2026-12-29, Linux): `make test-c` passes; `cargo test --features accel` passes (132 tests, Rust 1.91). Tests that need remu or a software Vulkan driver may skip.

**Not yet available:** nothing has been run on real RDNA 3 hardware, so there is no confirmed acceleration, Metal or display output. See the [support matrix](docs/support-matrix.md) for per-feature detail.

**Next milestone (RX 7800 XT):** KEXT loads, IP discovery succeeds, PSP reports SOS alive.

## Architecture

The driver is split into two independent components:

**Kernel-mode driver** — claims the PCIe device, maps MMIO BARs, allocates DMA memory, and loads PSP firmware. Implemented as an IOKit kernel extension (KEXT) matching the RDNA 3 PCI device.

**User-mode runtime** — Rust library/CLI (`rdna3ctl`) that speaks the KEXT ABI and builds PM4 command buffers. With the `accel` feature it compiles MSL/AIR to SPIR-V and drives a Vulkan/RADV bridge; the `runtime/metal_plugin` Objective-C layer exposes a Metal-shaped API on top of that bridge (not hardware-validated).

Core work:

- **PSP firmware loading** — stage bundled RDNA 3 firmware blobs (from `linux-firmware`, validated on the host and bundled in the KEXT) into DMA memory and trigger PSP authentication/loading.
- **IP discovery** — read the firmware's IP discovery table from VRAM and build the list of IP blocks (GC, SDMA, MMHUB, NBIO, MP0, ...) with their register bases. Printed to the log at start and by `rdna3ctl ip`.
- **SMU v13 mailbox** — talk to the power management firmware (MP1 v13.x) and read back its firmware version, driver interface version and running features (`rdna3ctl smu`). Read-only queries only, and only in bring-up mode.
- **Interrupts** — MSI through an IOKit interrupt event source (workloop), IH v6 ring setup and vector dispatch (CP end-of-pipe, CP faults, GPUVM page faults). Only in bring-up mode; see [docs/DRIVER.md](docs/DRIVER.md#interrupts).
- **GMC / GPUVM** — apertures, GART, page tables, VMIDs and TLB flush.
- **GC 11 command processor** — load and start the RLC, load PFP/ME/MEC (RS64) firmware, set up one graphics ring; MES pipe-0 boot.
- **RADV backend** — kernel side of the N48N user client used by the patched Mesa (see below).
- **DCN 3.2 display (boot + bringup)** — read back firmware-lit framebuffers (all pipes), stable scanout/page-flip path (address update under SURFACE_UPDATE_LOCK, flip status), polled vblank status/wait, modesetting for linear buffers (OTG timing + HUBP surface programming, bringup-gated), HPD sense/read, DP AUX/DPCD/EDID read, minimal DP link-training state machine, and logical output enumeration. Cold DP bring-up (DMUB boot, PHY through DMUB VBIOS commands, MPC, DIO, link training) is implemented but unverified on hardware; per-pipe DPPCLK/DP DTO, watermark writes and DPP/OPP setup are included; DML, HUBP DLG/TTU, power gating and HDMI are still missing.
- **Read-only default** — no hardware writes unless explicitly enabled.

## What Is Needed

**Testers with RX 7000 series cards.** The code cannot be validated on real RDNA 3 hardware by the developer. If you have any RDNA 3 card (RX 7600 / 7700 XT / 7800 XT / 7900 XTX, etc.) and are willing to test bring-up mode in a Hackintosh environment, please open an issue with:

- Exact card model and PCI ID
- macOS version
- Boot log (`dmesg` or relevant Console output)
- Whether PSP load timeout, GC register read failure, or kernel panic occurs

## Build and Usage

Host tests (any system with a C compiler and Cargo):

```bash
git clone https://github.com/vv1raq/Navi3Darwin.git
cd Navi3Darwin
make test
```

`make test` runs the test layers in one pass:

1. **C driver tests** (`make test-c`) — core/ring/discovery/SMU/GMC/PSP/firmware/IH/GFX/SDMA/MES/DCN/N48N against the mock HAL and register layer in `tests/`.
2. **remu RDNA3 ISA oracle** (`make test-remu`) — hand-encoded gfx1100 kernels run on the external [remu](https://github.com/Qazalin/remu) emulator to check SALU/VALU shader semantics. `make test` clones and builds remu into the ignored `build/remu/` (override with `REMU_REPO` or `REMU_LIB`); if it cannot be built, the tests print `SKIP` and the rest of the suite still runs.
3. **Rust runtime tests** (`make test-rust`) — `cargo test && cargo test --features accel`, covering protocol/ABI layout tests plus MSL/AIR->SPIR-V translation and the Vulkan/Metal bridge.
4. **Software Vulkan test** (`make test-vulkan-soft`) — runs a compiled MSL compute kernel through `rdna3::metal` -> SPIR-V -> Vulkan on Mesa lavapipe or SwiftShader, so the Vulkan path is exercised without a GPU. It auto-detects a software ICD manifest or accepts `NAVI3_SOFTWARE_VK_ICD=/path/to/manifest.json`; if none is installed it prints `SKIP`.

`make test-metal-plugin` syntax-checks the Objective-C Metal plugin against the macOS SDK (no link, no GPU). Real rendering requires a macOS system with Vulkan loader + RADV ICD and an AMD RDNA 3 GPU.

### Kernel extension (KEXT)

The driver is an IOKit kernel extension (KEXT). The repository includes `RDNA3Driver.xcodeproj`; open it in Xcode or build from the command line:

```bash
xcodebuild -project RDNA3Driver.xcodeproj -scheme RDNA3Driver -configuration Release build
```

The checked-in project builds unsigned (`CODE_SIGNING_ALLOWED = NO`), so no Apple account is needed just to compile. Loading a KEXT on macOS requires a kext-enabled build/signing setup and the appropriate system policy (for example, reduced security / kext consent depending on macOS version). Hardware initialization is enabled by the `RDNA3Bringup` property in `driver/kext/Info.plist` (default `false`). The KEXT bundles the Navi 31/32/33 firmware blobs from `driver/kext/Resources/` in `Contents/Resources`; verify a build with `./tools/check-kext-bundle.sh --device 0x747E` (`make check-kext`). See [docs/BRINGUP_RX7800XT.md](docs/BRINGUP_RX7800XT.md) for the RX 7800 XT bring-up runbook and [docs/RECOVERY_RUNBOOK.md](docs/RECOVERY_RUNBOOK.md) for failure diagnostics/recovery.

## Known Limitations

- **Vulkan/Metal graphics bridge is implemented but not hardware-verified.** The runtime loads the
  system Vulkan loader, enumerates AMD physical devices, creates an AMD logical device/graphics queue
  through the installed RADV-compatible ICD, and translates recorded Metal commands into Vulkan
  submissions (buffers/textures/samplers, MSL->SPIR-V compute/graphics pipelines, render passes,
  descriptor bindings, draws/dispatches, blits/mipmaps). No AMD RDNA 3 hardware/RADV runtime was
  available for end-to-end validation in this environment.
- **Custom CAMetalLayer/IOSurface scanout/standalone WSI is implemented in the Metal plugin.** `Navi3MetalLayer` is a CAMetalLayer-compatible layer that vends `Navi3MetalDrawable` objects backed by `Navi3MetalTexture` + `IOSurface`. `presentDrawable:` forwards to the drawable/layer presentation path, rendered frames are read back into IOSurfaces, and `Navi3StandalonePresenter` can display them in a standalone AppKit window or headless scanout sink without relying on the system CAMetalLayer. The new sources are wired into the Makefile and Xcode project; the path is still not hardware-validated in this environment.
- The MSL compiler covers a broad practical subset for graphics/compute bring-up (preprocessor conditionals/macros, enums, `sizeof`/`alignof`, `auto`, global threadgroup/device/constant-buffer variables, atomics/fences, SIMD-group ops, array/depth/MS/cube-array texture forms, sample/gather/read/write/query texture ops, interpolation/clip-cull/sample-mask builtins, matrix helpers, and `typedef`/`using` aliases), but it is still not a full Metal shader compiler (no templates/metaprogramming/overloads, incomplete stdlib/attribute/type coverage, and not full preprocessor semantics). The old AIR/LLVM textual IR translator remains available for tests but is not a full Metal AIR frontend.
- Display: modeset/page-flip/HPD/EDID/link paths are implemented in core + ABI but are bringup-gated and not hardware-validated; full DCN cold bring-up (DIO/PHY/MPC/DMUB messaging, HDMI/DP PHY programming) is incomplete
- Nothing has been run on real RDNA 3 hardware; all driver code is tested against mocks only
- No signed binary or installer is shipped; build and sign the `.kext` yourself
- User clients do not check privileges yet: any local process can open the driver
- No stability guarantee; may cause hangs or panics

## License

BSD-3-Clause.

## RADV (Mesa) Darwin patches

`mesa-patches/` holds the RADV macOS backend as a patch series on a pinned Mesa commit: 0001-0009 from [Cobalt64](https://github.com/Almosst-DEV/Cobalt64), MIT, plus 0010-0011 from this project (chip selection and IOKit lookup of the `RDNA3Driver` extension). `driver/native/` is the kernel side of that ABI.

Current N48N core (`driver/native/rdna3_n48n.c`):
- ABI 1.0 selectors 0..8: Hello/QueryInfo/ReadRegs/BoCreate/BoFree/GemVa/Ctx/Submit/WaitSeq.
- Host-memory import (selector 21, ABI 1.9): page-aligned caller memory imported as a SYSTEM BO, with ownership/lifecycle validation and per-client caps.
- Scanout/WSI selectors 9..14 (ABI 1.1): Query/Acquire/Register/Present/Status/Release with software-tracked state machine (validates BO/geometry/pitch/format, tracks slots/latches/presents). Real DCN programming remains a platform wiring task.
- Multi-queue submit routing: GFX/COMPUTE use GFX PM4 IB packets; SDMA uses SDMA IB packets (8-DW aligned). Queue emitters are registered via `rdna3_n48n_set_queue()`.
- VRAM path: BOs use the GMC VRAM allocator when available (physical VRAM domain) with GTT/system fallback where allowed.
- Synchronization: optional internal lock (`rdna3_n48n_set_lock`) serializes call/close/set_queue; when unset caller must serialize.

The KEXT wires `rdna3_gfx_ring_emit()` into `OpenNative()` in bring-up mode, but `Submit` answers NotReady until the CP is enabled. RS64 `gc_11_0_0_pfp/me/mec.bin` images are loaded by the RS64 direct loader (untested on hardware). The KEXT compiles with the included Xcode project on macOS (MacKernelSDK / Xcode kernel headers as configured by the project). The RADV macOS backend has been built successfully on macOS (x86_64, patched Mesa `26.3.0-devel`, `libvulkan_radeon.dylib` + ICD manifest), but it has not been loaded by a Vulkan loader or run on a GPU. Status: `mesa-patches/README.txt` and [docs/DRIVER.md](docs/DRIVER.md#n48n-radv-backend).



