# RDNA3Driver: 

AMD RDNA 3 (RX 7000, Navi 31/32/33) on macOS: a DriverKit extension plus a user-mode runtime.

## Layout
| Path | Language | Purpose |
|---|---|---|
| `driver/core/` | **C** | Core: probe, MMIO BAR lookup, bounds-checked register access, DMA slot table. Talks to hardware through HAL callbacks and is testable on a host (`make test-c`). |
| `driver/dext/` | C++ (.iig) | Thin DriverKit shim: HAL on top of `IOPCIDevice`/`IODMACommand`, plus the `IOUserClient`. DriverKit only allows C++, so the logic lives in the C core. |
| `runtime/` | **Rust** | IOKit client (FFI), PM4 encoder, command-buffer builder, and the `rdna3ctl` tool. `make test-rust`. |
| `driver/core/rdna3_discovery.{c,h}` | **C** | IP discovery: reads the firmware's IP discovery binary from VRAM and parses it into a table of IP blocks and register bases (`make test-c`). |
| `driver/core/rdna3_smu.{c,h}` | **C** | SMU v13 (MP1) mailbox: read-only probe of the SMU firmware version, driver interface version and running feature mask (`make test-c`). |
| `common/RDNA3Shared.h` | C | dext <-> user-space ABI (mirrored in `runtime/src/proto.rs`; `Info` is 72 bytes, `IPSummary` 32, `IPEntry` 72, `SMUInfo` 32, `GMCInfo` 88, all checked by tests). |

## Build
1. Xcode: New > Target > DriverKit Driver `RDNA3Driver`.
2. Add `driver/core/rdna3_core.{c,h}`, `driver/core/rdna3_discovery.{c,h}`, `rdna3_smu.{c,h}`, `rdna3_rebar.{c,h}`, `rdna3_vm.{c,h}`, `rdna3_gmc.{c,h}`, `rdna3_gmc_regs.h`, `common/RDNA3Shared.h`, and everything in `driver/dext/`. Header Search Paths: `common`, `driver/core`.
3. Use the provided `Info.plist` and `.entitlements`. You need a provisioning profile with `com.apple.developer.driverkit.transport.pci` (granted by Apple).
4. A host app using `SystemExtensions` activates the dext. For development: `systemextensionsctl developer on` and relaxed SIP/AMFI.
5. Runtime: `cd runtime && cargo build --release` on macOS, then `target/release/rdna3ctl` (`info`, `ip`, `smu`, `gmc`, `reg <hex>`).

## Verified / not verified
- Verified on Linux: the C core (mock HAL), IP discovery (see below), and the Rust PM4/cmdbuf/proto modules.
- **Not compiled**: the C++ dext and `device.rs`/`sys.rs` (they need Xcode and the macOS SDK). Check the PCIDriverKit signatures against the SDK.
- PM4 opcodes and the ACQUIRE_MEM/WRITE_DATA layouts follow amdgpu/Mesa. Verify the bits against RADV before submitting to real hardware.

## Notes on the original design description
- On RDNA 3 the MMIO registers are in BAR5 (VRAM is BAR0, doorbell is BAR2 at 2 MB). The lookup picks a BAR between 128 KB and 1 MB so the doorbell is not mistaken for registers; confirm in the log.
- DriverKit runs in user space, so a KEXT is not an option. PCIe dGPUs are not supported on Apple Silicon.
- User clients cannot write registers: the `WriteReg` selector was removed (number 2 stays reserved). Register writes come only from the driver's own bring-up code.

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

## SMU v13
The SMU (System Management Unit, MP1 in IP discovery) runs the power management firmware. Navi 31/32/33 use MP1 v13.0.x and talk to the driver through a three-register mailbox, implemented the way `smu_v13_0.c` / `smu_cmn.c` in amdgpu do it (`driver/core/rdna3_smu.{c,h}`).

| Register (dword offset in the MP1 block) | Role |
|---|---|
| `MP1_SMN_C2PMSG_66` (0x0282) | message, driver -> SMU |
| `MP1_SMN_C2PMSG_82` (0x0292) | argument, and the result after the SMU answered |
| `MP1_SMN_C2PMSG_90` (0x029a) | response, 0 while busy; `0x1` = OK, `0xfc` busy, `0xfd` prerequisite, `0xfe` unknown, `0xff` failed |

1. The MP1 base address is **not** hard-coded: it is `base[0]` of MP1 instance 0 from IP discovery, so the probe needs discovery to have succeeded and MP1 to be v13 (`RDNA3_E_NOENT` / `RDNA3_E_UNSUPP` otherwise).
2. One message: wait for a non-zero response (the previous message is done), write response = 0, argument, then the message, in that order; poll the response (up to 2000 polls, 1 ms apart); anything but `OK` is `RDNA3_E_REJECT`; then read the argument register. All ones means the device is gone (`RDNA3_E_NODEV`), no answer is `RDNA3_E_TIMEDOUT`.
3. `rdna3_smu_probe()` sends `GetSmuVersion` and `GetDriverIfVersion` (mandatory), then `TestMessage` (expects `arg + 1`) and `GetRunningSmuFeatures{Low,High}` (best effort, only set flags). The result is cached in `rdna3_core_t::smu_info` and exposed read-only through `kRDNA3GetSMUInfo`. The firmware version is `[31:24] program, [23:16] major, [15:8] minor, [7:0] debug`.

Only read-only messages exist in the code, and user space cannot send arbitrary SMU messages. Nothing changes clocks, power limits or SMU features. The mailbox is shared hardware state, so the probe runs once in `Start()` before `RegisterService()`; any later use has to serialise callers.

**It is a hardware write path, so it is opt-in.** The dext only probes when the `RDNA3Bringup` boolean in the IOKit personality (`Info.plist`, default `false`) is `true`; otherwise it logs `SMU probe skipped (read-only mode)`. DriverKit cannot read `boot-args`, which is why the switch is a personality property. `GetSMUInfo` returns `kIOReturnNotReady` when the probe did not run or failed. Look at the result with `rdna3ctl smu`, or in the log: `log stream --predicate 'eventMessage CONTAINS "RDNA3: SMU"'`.

Verified: the mailbox protocol ordering, timeouts, rejections, degraded probes and every IP-discovery dependency against a mock MP1 (`driver/core/test_smu.c`, also clean under ASan/UBSan), and the `SMUInfo` ABI layout on both sides. **Not verified on real RDNA 3 hardware**: the register offsets, the message IDs and the `TestMessage` echo come from the amdgpu source, and the probe has never run on a card. The dext glue is not compiled either. Please attach the `rdna3ctl smu` output (and `rdna3ctl ip`) to bring-up issues.

## GMC and GPUVM
`driver/core/rdna3_gmc.{c,h}`, `rdna3_vm.{c,h}`, `rdna3_rebar.{c,h}`. The sequence follows amdgpu `gmc_v11_0.c` and the `gfxhub_v3_0(_3)` / `mmhub_v3_0(_2)` files; register offsets (`rdna3_gmc_regs.h`) are generated from the amdgpu `asic_reg` headers and bases come from IP discovery. Supported: GC 11.0.0 / 11.0.2 / 11.0.3 with MMHUB 3.0.0 / 3.0.2; anything else is refused before the first write.

| GPU address range | Content |
|---|---|
| `FB_LOCATION_BASE` + VRAM size | VRAM aperture, left where the firmware put it; also the system aperture |
| AGP | disabled |
| top of the lower 47 bits (512 MB) | GART: VMID 0, flat table |
| VMID 1..7 | per-process 4-level, 4 KB page tables (VMID 8..15 are left to MES) |

All page tables and the dummy (fault) page are in system memory. TLB invalidation uses engine 17 on both hubs, with the semaphore on MMHUB. Setup runs only with `RDNA3Bringup` = true; `rdna3ctl gmc` shows the result. User clients cannot create VMs or map memory yet.

**Resizable BAR.** BAR0 and the ReBAR capability are read and logged, and `rdna3_gmc` reports how much VRAM the CPU can reach. `rdna3_rebar_resize()` exists and is tested, but needs a `bar_reassign` HAL callback: PCIDriverKit cannot move a BAR, so the dext does not resize. Enable Resizable BAR / Above 4G Decoding in the firmware setup.

**Not verified on real hardware.** Tested only against a mock register file. In particular:
- The default page for out-of-aperture accesses is a VRAM page 64 MB below the end of VRAM. Nothing confirms that the firmware leaves it free; override with `rdna3_gmc_config_t::scratch_vram_offset`.
- The GFXHUB may be powered off until the PSP/RLC firmware is loaded; init then fails with `RDNA3_E_NODEV`.
- CPU writes to the page tables assume coherent DMA memory (x86).

## Stage 2
PSP + firmware (following `amdgpu` psp_v13), SMU feature/clock control on top of the v13 mailbox, doorbell BAR2, IH/RLC/CP, rings, a submit selector, and a RADV-like runtime.

Log: `log stream --predicate 'eventMessage CONTAINS "RDNA3"'`
