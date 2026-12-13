# RDNA3Driver: 

AMD RDNA 3 (RX 7000, Navi 31/32/33) on macOS: a DriverKit extension plus a user-mode runtime.

## Layout
| Path | Language | Purpose |
|---|---|---|
| `driver/core/` | **C** | Core: probe, MMIO BAR lookup, bounds-checked register access, DMA slot table. Talks to hardware through HAL callbacks and is testable on a host (`make test-c`). |
| `driver/dext/` | C++ (.iig) | Thin DriverKit shim: HAL on top of `IOPCIDevice`/`IODMACommand`, plus the `IOUserClient`. DriverKit only allows C++, so the logic lives in the C core. |
| `runtime/` | **Rust** | IOKit client (FFI), PM4 encoder, command-buffer builder, and the `rdna3ctl` tool. `make test-rust`. |
| `driver/core/rdna3_discovery.{c,h}` | **C** | IP discovery: reads the firmware's IP discovery binary from VRAM and parses it into a table of IP blocks and register bases (`make test-c`). |
| `common/RDNA3Shared.h` | C | dext <-> user-space ABI (mirrored in `runtime/src/proto.rs`; `Info` is 72 bytes, `IPSummary` 32, `IPEntry` 72, all checked by tests). |

## Build
1. Xcode: New > Target > DriverKit Driver `RDNA3Driver`.
2. Add `driver/core/rdna3_core.{c,h}`, `driver/core/rdna3_discovery.{c,h}`, `common/RDNA3Shared.h`, and everything in `driver/dext/`. Header Search Paths: `common`, `driver/core`.
3. Use the provided `Info.plist` and `.entitlements`. You need a provisioning profile with `com.apple.developer.driverkit.transport.pci` (granted by Apple).
4. A host app using `SystemExtensions` activates the dext. For development: `systemextensionsctl developer on` and relaxed SIP/AMFI.
5. Runtime: `cd runtime && cargo build --release` on macOS, then `target/release/rdna3ctl` (`info`, `ip`, `reg <hex>`).

## Verified / not verified
- Verified on Linux: the C core (mock HAL), IP discovery (see below), and the Rust PM4/cmdbuf/proto modules.
- **Not compiled**: the C++ dext and `device.rs`/`sys.rs` (they need Xcode and the macOS SDK). Check the PCIDriverKit signatures against the SDK.
- PM4 opcodes and the ACQUIRE_MEM/WRITE_DATA layouts follow amdgpu/Mesa. Verify the bits against RADV before submitting to real hardware.

## Notes on the original design description
- On RDNA 3 the MMIO registers are in BAR5 (VRAM is BAR0, doorbell is BAR2 at 2 MB). The lookup picks a BAR between 128 KB and 1 MB so the doorbell is not mistaken for registers; confirm in the log.
- DriverKit runs in user space, so a KEXT is not an option. PCIe dGPUs are not supported on Apple Silicon.
- `WriteReg` is for bring-up only and should be removed afterwards.

## IP discovery
Implemented the way `amdgpu_discovery.c` does it, so register bases are looked up instead of hard-coded.

1. Wait for `MP0_SMN_C2PMSG_33` bit 31 (IFWI init done, up to 2 s; continues on timeout like amdgpu).
2. `RCC_CONFIG_MEMSIZE` (0xde3 dwords) gives the VRAM size in MB. All ones means the device is not responding; zero means the table is in system memory, which is not supported.
3. The binary sits at `vram_size - 64 KB`. If the `0x28211407` signature is not there, `DRIVER_SCRATCH_0/1/2` give the offset and size.
4. VRAM is read through `MM_INDEX` / `MM_INDEX_HI` / `MM_DATA` (same sequence as `amdgpu_device_mm_access`). These are the only registers it writes. The BAR0 aperture cannot be used, since the table is at the end of VRAM, beyond a 256 MB window without resizable BAR.
5. `rdna3_discovery_parse()` checks the signature, both checksums, version and every offset, then extracts all IP blocks (hw id, instance, version, base addresses). Binary header v1/v2 and IP table v2-v4 (32- and 64-bit bases) are handled.

Lookups: `rdna3_ip_find`, `rdna3_ip_base(core, hw_id, instance, idx, &base)` (bases are in dwords: byte address = `(base + reg) * 4`), `rdna3_ip_count`, `rdna3_ip_get`. The dext logs every IP at start (`log stream --predicate 'eventMessage CONTAINS "RDNA3"'`) and `rdna3ctl ip` prints the table; please attach that output to bring-up issues.

Failure is not fatal: the driver still loads, `GetIPSummary` returns `kIOReturnNotReady`, and the log shows the error code (-2 no device, -6 not found, -7 corrupt data).

Verified: parser against synthetic binaries (including corrupt/truncated inputs), against a real `vega10_ip_discovery.bin` from linux-firmware (22 IPs, GC base 0x2000), and `load` against a mock GPU. **Not verified on real RDNA 3 hardware**: the register offsets and the VRAM read path are taken from the current amdgpu source and the live read has never run on a card.

## Stage 2
PSP + firmware (following `amdgpu` psp_v13), doorbell BAR2, GMC/IH/RLC/CP, rings, a submit selector, and a RADV-like runtime.

Log: `log stream --predicate 'eventMessage CONTAINS "RDNA3"'`
