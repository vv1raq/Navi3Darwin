# Navi3Darwin

Experimental macOS driver for AMD RDNA 3 (Navi 3x) GPUs.

**Main target:** AMD RX 7800 XT (Navi 32, `0x747E`)  
**Status:** pre-alpha / experimental (no hardware-validated acceleration, Metal, or display output yet)  
**Current version:** 0.0.1e

## Overview

Navi3Darwin is an independent, from-scratch driver project for AMD Radeon RX 7000 series GPUs (Navi 31/32/33) on macOS. It is not based on or derived from any existing third-party macOS GPU driver project.

Apple's native AMD stack ends at RDNA 2 (Navi 2x); RDNA 3 devices are not initialized by `AMDRadeonX6000`. This project implements its own kernel-mode and user-mode components for RDNA 3 bring-up.

## Current Status

**Pre-alpha.** Core driver logic is implemented and host-tested; real hardware validation is the next milestone.

| Area | Status | Notes |
|---|---|---|
| PCI attach / IP discovery / read-only default | Implemented | Mock-tested; bring-up gated for hardware writes |
| PSP / SMU / GMC-GPUVM / interrupts | Implemented (partial) | Bring-up gated; not hardware-validated |
| GFX / MES / SDMA / rings | Implemented (partial) | Bring-up gated; not hardware-validated |
| DCN 3.2 display | Partial | Scanout/modeset/HPD/EDID/link paths implemented in code; cold bring-up not hardware-validated |
| Shader compiler | Partial | [`msl2spirv`](#shader-compiler) translates supported MSL, AIR and LLVM IR to SPIR-V and reads Apple metallib archives |
| Vulkan/Metal runtime | Partial | Host and mock tests cover the bridge. End-to-end RDNA 3 hardware validation is pending |
| KEXT build/packaging | Working on macOS | Xcode build, bundle check, package script, release artifacts |

**Validated on host (macOS):** `make test` (C mock tests + remu ISA oracle + Rust tests + optional software Vulkan test), `make test-kext`, `make test-metal-plugin`, `make metal-plugin-bundle`, `make kext` / Xcode KEXT build.  
**Not validated:** real RDNA 3 hardware bring-up, firmware load on hardware, ring submission on hardware, display output, Metal acceleration.

**Next milestone (RX 7800 XT):** KEXT loads, IP discovery succeeds, PSP reports SOS alive.

## Architecture

### Kernel (IOKit KEXT)
- Claims the RDNA 3 PCIe device, maps MMIO/BARs, allocates DMA memory.
- Loads/bundles Navi 31/32/33 firmware blobs (`driver/kext/Resources/`).
- Implements PSP bootstrap, IP discovery, SMU mailbox, GMC/GPUVM, IH/interrupts, GFX/MES/SDMA rings, DCN display paths, and N48N kernel ABI for the RADV path.
- **Safe Probe is enabled by default.** The KEXT reports PCI identity and BAR sizes in IORegistry without opening the provider or enabling MMIO, DMA, power management, the accelerator or user clients. See the [boot diagnostics checklist](docs/RECOVERY_RUNBOOK.md#pci-only-first-boot).
- Only an explicit boolean `RDNA3SafeProbe=false` permits IP discovery, which writes MMIO index registers. Hardware bring-up additionally requires `RDNA3Bringup=true` and matching IP versions.

### User-space runtime
- Rust runtime/CLI (`rdna3ctl`) in `runtime/` for KEXT ABI and PM4 command buffers.
- The `accel` feature enables the Vulkan/RADV bridge and the `msl2spirv` CLI. The CLI and Metal library loader share the AIR and LLVM input path.
- Objective-C Metal plugin (`runtime/metal_plugin/`) exposes a Metal-shaped API on top of the bridge (experimental, not hardware-validated).

## Build

### Host tests

```bash
git clone https://github.com/vv1raq/Navi3Darwin.git
cd Navi3Darwin
make test
```

`make test` runs:
1. `make test-c` — C driver tests against the mock HAL/register layer.
2. `make test-remu` — RDNA3 ISA oracle tests (optional; clones/builds remu if needed; skips gracefully if unavailable).
3. `make test-rust` — Rust runtime tests (`cargo test` + `cargo test --features accel`).
4. `make test-vulkan-soft` — software Vulkan smoke test (lavapipe/SwiftShader; skips if no ICD is available).

Useful targets:
- `make test-kext` — C++ KEXT mock/lifecycle/ABI tests.
- `make test-metal-plugin` — syntax-check Objective-C Metal plugin against macOS SDK.
- `make check-kext` — verify a built `RDNA3Driver.kext` bundle/firmware.

### Shader compiler

You can compile shaders and inspect libraries without loading the KEXT or installing an RDNA 3 GPU. Run these commands from the repository root with Rust and Cargo installed.

```bash
cd runtime
cargo build --features accel --bin msl2spirv
target/debug/msl2spirv --help
```

| Input | What the compiler accepts |
|---|---|
| `.metal`, `.msl` | Metal source, including compute, vertex and fragment shaders within the supported MSL subset |
| `.metallib` | Apple MTLB archives with embedded AIR. Use `--list` to inspect the function directory before choosing an entry |
| `.air`, `.bc` | Raw or wrapped LLVM bitcode. Disassembly uses `llvm-dis` or a compatible Clang if `llvm-dis` is missing |
| `.ll` | Textual LLVM IR. Without AIR metadata, the entry must have signature `void ()` and defaults to the kernel stage |

From `runtime/`, substitute your file and function names below. Use `--entry` to select one function for output. The optional `--validate` flag runs `spirv-val` from SPIRV-Tools before writing the file. The default target is Vulkan 1.1. MSL mesh, object and ray tracing entries use SPIR-V 1.4 with Vulkan 1.2 validation.

```bash
target/debug/msl2spirv shader.metal --entry twice -o twice.spv
target/debug/msl2spirv library.metallib --list
target/debug/msl2spirv library.metallib --entry add_one --validate -o add.spv
target/debug/msl2spirv compute.air --validate -o compute.spv
target/debug/msl2spirv shader.ll --stage kernel --entry main -o main.spv
```

Listing a metallib directory does not compile its functions. AIR translation supports kernel buffers and scalar thread IDs. Graphics stage inputs and outputs or unsupported intrinsics can prevent translation even when a function appears in the list. See the [compiler guide](runtime/MSL.md) for a sample shader, validation tests and known limitations.

### macOS KEXT (Xcode)

```bash
make kext
# or:
xcodebuild -project RDNA3Driver.xcodeproj -scheme RDNA3Driver -configuration Release CODE_SIGNING_ALLOWED=NO build
```

Output: `build/DerivedData/Build/Products/Release/RDNA3Driver.kext` (with `make kext`).

The checked-in project builds unsigned. Loading a KEXT requires appropriate macOS security/kext consent settings. Hardware initialization is controlled by `RDNA3Bringup` in `driver/kext/Info.plist` (default `false`).

Verify bundle/firmware:

```bash
./tools/check-kext-bundle.sh --device 0x747E
# or: make check-kext
```

See [docs/BRINGUP_RX7800XT.md](docs/BRINGUP_RX7800XT.md) and [docs/RECOVERY_RUNBOOK.md](docs/RECOVERY_RUNBOOK.md).

### Metal plugin bundle (macOS)

```bash
cd runtime && cargo build --release --features accel
cd ..
make metal-plugin-bundle
```

Output: `build/Navi3MetalPlugin.metalplugin`.

### MSL language coverage

Also supported: user functions taking `thread`, `device` and `threadgroup` references, `device` pointers and `constant T&`; pointer offsets; `struct`/`class` member functions; `namespace` (flattened); `[[function_constant(n)]]` as specialization constant `n`.

Known gaps:

- Inline `constexpr sampler` declarations and argument buffers are rejected.
- Indexing a `[[threadgroup(n)]]` pointer parameter produces invalid SPIR-V.
- The Metal runtime does not pass function constant values yet, so they read as zero/false.
- Device pointer parameters need the Vulkan `variablePointersStorageBuffer` feature.
- This is a subset of MSL, not the whole language or standard library.

## What Is Needed

**Testers with RX 7000 series cards** (RX 7600 / 7700 XT / 7800 XT / 7900 XTX / etc.) willing to test bring-up in a controlled macOS/Hackintosh environment.

Please open an issue with:
- exact GPU model and PCI ID
- macOS version and boot setup
- relevant boot log (`dmesg` / Console)
- result (panic, PSP timeout, IP discovery failure, etc.)

## Limitations

- No real RDNA 3 hardware validation yet.
- No confirmed 3D/compute acceleration, Metal output, or display output on hardware.
- Vulkan/Metal bridge is implemented but not end-to-end hardware-verified.
- CAMetalLayer/IOSurface/standalone presenter path exists but is not hardware-verified.
- MSL and AIR support is partial. SPIR-V validation checks the generated module without executing it on a GPU.
- DCN cold bring-up/power management/HDMI/full DML path is incomplete.
- KEXT is unsigned; no installer is shipped.
- User clients do not enforce privilege checks yet.
- Experimental software: may hang or panic.

## RADV (Mesa) Darwin patches

`mesa-patches/` contains the RADV macOS backend patch series on a pinned Mesa commit: 0001-0009 from [Cobalt64](https://github.com/Almosst-DEV/Cobalt64) (MIT), plus 0010-0011 from this project. `driver/native/` provides the kernel-side N48N ABI.

N48N highlights:
- ABI 1.0 selectors 0..8 (Hello/QueryInfo/ReadRegs/BoCreate/BoFree/GemVa/Ctx/Submit/WaitSeq)
- host-memory import (selector 21, ABI 1.9)
- scanout/WSI selectors 9..14 (software-tracked state machine; real DCN programming still pending)
- GFX/COMPUTE + SDMA submit routing
- VRAM/GTT BO path with fallback where allowed

Status/details: [docs/DRIVER.md](docs/DRIVER.md#n48n-radv-backend) and `mesa-patches/README.txt`.

## License

BSD-3-Clause.
