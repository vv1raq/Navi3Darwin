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

The optional layers can be pointed at existing installs with `REMU_LIB=/path/to/libremu.so`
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

## Documentation

- [docs/DRIVER.md](DRIVER.md) — architecture, register/protocol notes, bring-up order.
- [docs/security.md](security.md) — scope and safety rules for this driver.

## Hardware bring-up

The driver only initializes hardware when the `RDNA3Bringup` property in
`driver/dext/Info.plist` is set. Report issues with the card model/PCI ID, macOS
version, and `rdna3ctl` output.
