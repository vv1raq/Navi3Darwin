# RDNA3Driver: base (stage 1)

AMD RDNA 3 (RX 7000, Navi 31/32/33) on macOS: a DriverKit extension plus a user-mode runtime.

## Layout
| Path | Language | Purpose |
|---|---|---|
| `driver/core/` | **C** | Core: probe, MMIO BAR lookup, bounds-checked register access, DMA slot table. Talks to hardware through HAL callbacks and is testable on a host (`make test-c`). |
| `driver/dext/` | C++ (.iig) | Thin DriverKit shim: HAL on top of `IOPCIDevice`/`IODMACommand`, plus the `IOUserClient`. DriverKit only allows C++, so the logic lives in the C core. |
| `runtime/` | **Rust** | IOKit client (FFI), PM4 encoder, command-buffer builder, and the `rdna3ctl` tool. `make test-rust`. |
| `common/RDNA3Shared.h` | C | dext <-> user-space ABI (mirrored in `runtime/src/proto.rs`; `Info` is 72 bytes, checked by a test). |

## Build
1. Xcode: New > Target > DriverKit Driver `RDNA3Driver`.
2. Add `driver/core/rdna3_core.{c,h}`, `common/RDNA3Shared.h`, and everything in `driver/dext/`. Header Search Paths: `common`, `driver/core`.
3. Use the provided `Info.plist` and `.entitlements`. You need a provisioning profile with `com.apple.developer.driverkit.transport.pci` (granted by Apple).
4. A host app using `SystemExtensions` activates the dext. For development: `systemextensionsctl developer on` and relaxed SIP/AMFI.
5. Runtime: `cd runtime && cargo build --release` on macOS, then `target/release/rdna3ctl` (`info`, `reg <hex>`).

## Verified / not verified
- Verified on Linux: the C core (mock HAL) and the Rust PM4/cmdbuf/proto modules.
- **Not compiled**: the C++ dext and `device.rs`/`sys.rs` (they need Xcode and the macOS SDK). Check the PCIDriverKit signatures against the SDK.
- PM4 opcodes and the ACQUIRE_MEM/WRITE_DATA layouts follow amdgpu/Mesa. Verify the bits against RADV before submitting to real hardware.

## Notes on the original design description
- On RDNA 3 the MMIO registers are in BAR5 (VRAM is BAR0, doorbell is BAR2 at 2 MB). The lookup picks a BAR between 128 KB and 1 MB so the doorbell is not mistaken for registers; confirm in the log.
- DriverKit runs in user space, so a KEXT is not an option. PCIe dGPUs are not supported on Apple Silicon.
- `WriteReg` is for bring-up only and should be removed afterwards.

## Stage 2
PSP + firmware (following `amdgpu` psp_v13), doorbell BAR2, GMC/IH/RLC/CP, rings, a submit selector, and a RADV-like runtime.

Log: `log stream --predicate 'eventMessage CONTAINS "RDNA3"'`
