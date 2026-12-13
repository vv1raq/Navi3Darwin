# Navi3Darwin

Experimental macOS driver bring-up for AMD RDNA 3 (Navi 3x) GPUs.

## Overview

Navi3Darwin is a fork of [RX4Darwin](https://github.com/NullMoth/RX4Darwin) (BSD-3) targeting AMD Radeon RX 7000 series GPUs (Navi 31/32/33) on macOS. Apple's native AMD driver stack ends at RDNA 2 (Navi 2x); RDNA 3 devices are not recognized or initialized by `AMDRadeonX6000`. This project attempts the minimum viable bring-up path: load PSP firmware, map GC 11 registers, and probe DCN 3.2 display initialization.

**Status: very early bring-up.** The driver loads in read-only mode and performs no GPU initialization by default. Only when booted with the `rdna3-bringup` argument does it attempt firmware loading and register configuration. No graphics acceleration, no Metal, no display output.

## Technical Approach

Navi3Darwin follows the RX4Darwin architecture: a Lilu plugin kext that extends Apple's generic `IONDRVFramebuffer` at runtime. Core work:

- **PSP firmware loading** — stage RDNA 3 firmware blobs (`gc_11_0_*`, `psp_13_0_*`) from `linux-firmware` into DMA memory and trigger PSP authentication/loading.
- **GC 11 register map** — establish an access layer for RDNA 3 graphics core registers as a foundation for command processor initialization.
- **DCN 3.2 boot display** — attempt display controller initialization to obtain basic firmware framebuffer output (non-accelerated).
- **Read-only default** — no hardware writes unless explicitly enabled, to avoid unpredictable state on unverified devices.

## Relation to Other Projects

| Project | Goal | Status |
|---|---|---|
| **Navi3Darwin** (this) | RX4Darwin-based bring-up, firmware/register port | Read-only default, opt-in |
| **RedNavi** (Helemen7) | Native driver: display + Vulkan (RADV) + Metal | Research prototype, Navi 32 (RX 7800 XT) first |
| **vermilion** (leolivm) | RX 7900 XT (Navi 31): acceleration, high refresh, multi-monitor | Experimental |
| **RDNA3-Hackintosh** (Voten641) | Full kext + framebuffer + Metal plugin, desktop working under QEMU passthrough | Untested on bare metal, ~4.4 fps desktop |

Navi3Darwin focuses on the smallest verifiable bring-up path: get the card alive (PSP load succeeds, registers readable/writable) before pursuing display or compute. The other projects take more aggressive full-driver routes with different hardware-validation bottlenecks.

## What Is Needed

**Testers with RX 7000 series cards.** The code cannot be validated on real RDNA 3 hardware by the developer. If you have any RDNA 3 card (RX 7600 / 7700 XT / 7800 XT / 7900 XTX, etc.) and are willing to test `rdna3-bringup` mode in a Hackintosh environment, please open an issue with:

- Exact card model and PCI ID
- macOS version
- Boot log (`dmesg` or relevant Console output)
- Whether PSP load timeout, GC register read failure, or kernel panic occurs

These reports are the only path from "code exists" to "runs on real hardware."

## Build and Usage

**Prerequisites:** Xcode command-line tools, Lilu.kext, WhateverGreen.kext (for debugging).

```bash
git clone https://github.com/vv1raq/Navi3Darwin.git
cd Navi3Darwin
xcodebuild -scheme Navi3Darwin
```

Place the resulting kext in OpenCore's `Kexts/` directory and add `rdna3-bringup` to `boot-args` in `config.plist` to enable experimental initialization. Removing the argument restores read-only mode.

## Known Limitations

- No graphics acceleration, no Metal, no WindowServer compositing
- Display output limited to firmware framebuffer level (if any)
- Only tested on RDNA 3 sub-models reported by testers
- No stability guarantee; may cause hangs or panics

## License

BSD-3-Clause, inherited from RX4Darwin.
