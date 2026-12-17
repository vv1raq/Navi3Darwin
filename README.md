# Navi3Darwin

Experimental macOS driver for AMD RDNA 3 (Navi 3x) GPUs.

**Current version: 0.0.1 (pre-alpha, experimental).**

## Overview

Navi3Darwin is an independent, from-scratch driver project targeting AMD Radeon RX 7000 series GPUs (Navi 31/32/33) on macOS. It does not depend on, fork from, or reuse code from any existing third-party macOS GPU driver project.

Apple's native AMD driver stack ends at RDNA 2 (Navi 2x); RDNA 3 devices are not recognized or initialized by `AMDRadeonX6000`. This project implements its own kernel-mode and user-mode components to bring up RDNA 3 hardware on macOS.

**Status: early bring-up.** The driver loads in read-only mode and performs no GPU initialization by default. Register configuration and firmware loading (PSP SOS, GC microcode) run only when the `RDNA3Bringup` property is set, and none of it has been validated on real hardware. No graphics acceleration, no Metal, no display output.

## Architecture

The driver is split into two independent components:

**Kernel-mode driver** — claims the PCIe device, maps MMIO BARs, allocates DMA memory, and loads PSP firmware. Implemented as a DriverKit extension holding the `com.apple.developer.driverkit.transport.pci` entitlement.

**User-mode runtime** — generates PM4 command packets, includes a minimal AIR/LLVM-IR to SPIR-V translator (the `accel` feature), and submits work through an `IOUserClient` interface exposed by the kernel driver. The shader translator is a strict subset and is not wired to the Metal skeleton or the GPU submission path.

Core work:

- **PSP firmware loading** — stage RDNA 3 firmware blobs from `linux-firmware` into DMA memory and trigger PSP authentication/loading.
- **IP discovery** — read the firmware's IP discovery table from VRAM and build the list of IP blocks (GC, SDMA, MMHUB, NBIO, MP0, ...) with their register bases. Printed to the log at start and by `rdna3ctl ip`.
- **SMU v13 mailbox** — talk to the power management firmware (MP1 v13.x) and read back its firmware version, driver interface version and running features (`rdna3ctl smu`). Read-only queries only, and only in bring-up mode.
- **Interrupts** — MSI through a DriverKit interrupt dispatch source, IH v6 ring setup and vector dispatch (CP end-of-pipe, CP faults, GPUVM page faults). Only in bring-up mode; see [docs/DRIVER.md](docs/DRIVER.md#interrupts).
- **GMC / GPUVM** — apertures, GART, page tables, VMIDs and TLB flush.
- **GC 11 command processor** — load and start the RLC, load PFP/ME/MEC (RS64) firmware, set up one graphics ring; MES pipe-0 boot.
- **RADV backend** — kernel side of the N48N user client used by the patched Mesa (see below).
- **DCN 3.2 boot display** — read back the framebuffer the firmware already lit and optionally move its scanout address. No modesetting.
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

`make test` runs the C host tests and the Rust tests (including the `accel` feature: the minimal AIR/LLVM-IR -> SPIR-V translator and the `navi3_*` Metal FFI lifecycle/refusal tests). The Objective-C Metal plugin is a recording skeleton and is not built here. The shader tests use `llvm-as`/`llvm-dis` and `spirv-val` when they are installed and skip those checks otherwise. `shader::compile` itself requires `spirv-val`, and `llvm-dis` for bitcode input, on `PATH`; see [docs/DRIVER.md](docs/DRIVER.md#air-to-spir-v-shader-translator) for the supported IR subset and the Metal AIR gaps.

### DriverKit extension

The driver is a DriverKit extension, not a kext. The repository includes `RDNA3Driver.xcodeproj`; open it in Xcode (DriverKit SDK 24.4) or build from the command line:

```bash
xcodebuild -project RDNA3Driver.xcodeproj -scheme RDNA3Driver -configuration Release build
```

The checked-in project builds unsigned (`CODE_SIGNING_ALLOWED = NO`), so no Apple account is needed just to compile. To load the `.dext` on a Mac, enable signing with your development team and a provisioning profile containing `com.apple.developer.driverkit.transport.pci` (granted by Apple), then activate it from a host app using `SystemExtensions`; see [docs/DRIVER.md](docs/DRIVER.md#build). Hardware initialization is enabled by the `RDNA3Bringup` property in `driver/dext/Info.plist` (default `false`).

## Known Limitations

- No graphics acceleration, no Metal, no WindowServer compositing
- The Metal plugin bundle records commands but has no Vulkan/PM4 translation,
  compute, blit or presentation path; it is not wired to the dext
- The shader translator handles only a strict textual LLVM IR subset with one
  AIR stage metadata line; it does not consume real Metal AIR metadata,
  arguments, stage interfaces or MSL intrinsics, and emitted SPIR-V is not
  connected to any driver or GPU path
- Display output limited to firmware framebuffer level (if any)
- Nothing has been run on real RDNA 3 hardware; all driver code is tested against mocks only
- No signed binary or installer/host app is shipped; build and sign the `.dext` yourself
- No stability guarantee; may cause hangs or panics

## License

BSD-3-Clause.

## RADV (Mesa) Darwin patches

`mesa-patches/` holds the RADV macOS backend as a patch series on a pinned Mesa commit: 0001-0009 from [Cobalt64](https://github.com/Almosst-DEV/Cobalt64), MIT, plus 0010-0011 from this project (chip selection and IOKit lookup of the `RDNA3Driver` extension). `driver/native/` is the kernel side of that ABI. It implements only the N48N v1.0 core selectors and reports ABI 1.0 (minor 0), so Mesa keeps the scanout and host-memory-import extensions disabled. Every BO lives in system memory (no physical VRAM allocator, PRT, host-memory import, scanout/WSI or compute queue). The dext wires `rdna3_gfx_ring_emit()` into `OpenNative()` in bring-up mode, but `Submit` answers NotReady until the CP is enabled. Current RS64 `gc_11_0_0_pfp/me/mec.bin` images are loaded by the RS64 direct loader, which is untested on hardware. The dext compiles with the included Xcode project on macOS (DriverKit SDK 24.4), but RADV/Mesa has not been built on macOS and nothing has been run on a GPU. Status: `mesa-patches/README.txt` and [docs/DRIVER.md](docs/DRIVER.md#n48n-radv-backend).
