# RDNA3Driver

AMD RDNA 3 (RX 7000, Navi 31/32/33) on macOS: an IOKit kernel extension (KEXT) plus a user-mode runtime.

## Layout
| Path | Language | Purpose |
|---|---|---|
| `driver/core/` | **C** | Device probe, BAR lookup, register access, DMA slots, IP discovery, PSP secure-OS boot, firmware image validation, Resizable BAR. |
| `driver/smu/` | **C** | SMU v13 mailbox (read-only probe). |
| `driver/gmc/` | **C** | Apertures, GART, GPUVM page tables, VMIDs, TLB flush. |
| `driver/dcn/` | **C** | DCN 3.2 boot display: read-only readback of the firmware-lit pipes and an opt-in scanout address move. |
| `driver/native/` | **C** | Kernel half of the RADV Darwin backend: the N48N user-client server (v1.0 core + ReadRegs + multi-queue submit routing) on top of GMC/GPUVM. |
| `driver/kext/` | C++ | IOKit KEXT shim: HAL on top of `IOPCIDevice`/`IODMACommand`, plus the `IOUserClient`. |
| `driver/dext/` | C++ (.iig) | Legacy DriverKit (DEXT) shim kept for reference. |
| `common/RDNA3Shared.h` | C | driver <-> user-space ABI, mirrored in `runtime/src/proto.rs` (`Info` is 72 bytes, `IPSummary` 32, `IPEntry` 72, `SMUInfo` 32, `GMCInfo` 88, `PSPInfo` 32, `DCNInfo` 272, `IHStats` 72, all checked by tests). |
| `runtime/` | **Rust** | IOKit client, PM4 encoder, command-buffer builder, `rdna3ctl`. |
| `runtime/metal_plugin/` | Objective-C | Metal-shaped plugin wired to the Rust/Vulkan bridge (MSL/AIR->SPIR-V, command recording, submission/present paths); not hardware-validated. |
| `tests/` | **C** | Host tests of the C code against mock hardware (`make test-c`). |
| `tools/` | Python | `gen_gmc_regs.py` regenerates `rdna3_gmc_regs.h` from the Linux headers. |
| `RDNA3Driver.xcodeproj/` | Xcode | KEXT target, build settings and shared `RDNA3Driver` scheme. |

The C code has no DriverKit/IOKit dependencies and reaches the hardware only through HAL callbacks, so it builds both into the KEXT and into the host tests.

## Build

### Kernel extension (KEXT)
Open `RDNA3Driver.xcodeproj` in Xcode and build the `RDNA3Driver` scheme (KEXT, macOS SDK), or run:

```bash
xcodebuild -project RDNA3Driver.xcodeproj -scheme RDNA3Driver -configuration Release build
```

The project already contains the `.c`/`.h` sources from `driver/core/`, `driver/smu/`, `driver/gmc/`, `driver/dcn/`, `driver/native/`, `common/RDNA3Shared.h`, everything in `driver/kext/`, the header search paths, and `Info.plist`.

`CODE_SIGNING_ALLOWED = NO` is set so the project compiles without an Apple account; that produces an unsigned `.kext`, which cannot be loaded on a stock system. Loading a KEXT requires appropriate signing and system policy (SIP/kext consent / reduced security depending on macOS version). For development use a VM or a test machine with relaxed kext restrictions.

Check a built bundle with `./tools/check-kext-bundle.sh --device 0x747E` (or `make check-kext`): it verifies `Info.plist`, the Mach-O driver binary, kernel-only bundle layout (no runtime/tests/Metal plugin), all required firmware resources for the target PCI ID, and re-runs the host firmware header validation. Firmware blobs are committed under `driver/kext/Resources/` and staged into `Contents/Resources`; `tests/test_fw_resources.c` validates every bundled blob and cross-checks the IP versions against the catalog. For the RX 7800 XT (`0x747E`) step-by-step bring-up scenario, see [BRINGUP_RX7800XT.md](BRINGUP_RX7800XT.md).

### Runtime
`cd runtime && cargo build --release` on macOS, then `target/release/rdna3ctl` (`info`, `ip`, `smu`, `gmc`, `psp`, `dcn`, `ih`, `scanout <pipe> <mc>`, `fw <file.bin> [vram-offset]` (PSP SOS only), `fw-gc <type> <file.bin>` (GC/MES firmware: `rlc|pfp|me|mec|mes|mes_kiq`, selector 16), `submit <ring>`, `reg <hex>`). The `runtime/metal_plugin` bundle builds via `make metal-plugin-bundle` / `runtime/metal_plugin/Navi3MetalPlugin.xcodeproj`; see `runtime/metal_plugin/README.md`.

`fw-gc` reads the firmware file, uploads it to a DMA slot, and issues `kRDNA3LoadGCFirmware` (selector 16) with the selected `rdna3_fw_kind_t`. It does not write MMIO registers from userspace; the kernel driver validates and loads the image (and, for MES, boots pipe 0 / starts MEC as implemented by the driver). Use the PSP `fw` command for `psp_*_sos.bin`.

## Verified / not verified
- Verified on Linux: the C core (mock HAL), IP discovery (see below), and the Rust PM4/cmdbuf/proto modules.
- Verified build on macOS: the legacy DEXT shim compiled with the included Xcode project against DriverKit SDK 24.4; the KEXT port has been source-converted but has not been built or run on hardware in this environment.
- Verified on macOS (host, no hardware): Rust runtime/tests compile and pass (`cargo test` and `cargo test --features accel`, including the software Vulkan smoke test when an ICD is available). Not run against real RDNA 3 hardware.
- Code-complete (not hardware-validated): KEXT accelerator nub (`RDNA3Accelerator`, IOAccelerator subclass) is matched from RDNA3Driver and publishes `MetalPluginName`/`MetalPluginClassName`/`IOAcceleratorFamily` dynamically; Metal plugin exposes WindowServer-relevant SPI (`newTextureWithDescriptor:iosurface:plane:options:`, `newLinearTextureWithDescriptor:...`, `newBufferWithIOSurface:`, `userDictionary`/`deviceUserDictionary`) and real-registryID lookup. Real macOS/AMD RDNA3 hardware validation is still required.
- PM4 opcodes and the ACQUIRE_MEM/WRITE_DATA layouts follow amdgpu/Mesa. Verify the bits against RADV before submitting to real hardware.

## Notes on the original design description
- On RDNA 3 the MMIO registers are in BAR5 (VRAM is BAR0, doorbell is BAR2 at 2 MB). The lookup picks a BAR between 128 KB and 1 MB so the doorbell is not mistaken for registers; confirm in the log.
- This port targets the IOKit KEXT model (in-kernel). PCIe dGPUs are not supported on Apple Silicon; the practical target is Intel/AMD Hackintosh macOS.
- User clients cannot write registers: the `WriteReg` selector was removed (number 2 stays reserved). Register writes come only from the driver's own bring-up code.

## IP discovery
Implemented the way `amdgpu_discovery.c` does it, so register bases are looked up instead of hard-coded.

1. Wait for `MP0_SMN_C2PMSG_33` bit 31 (IFWI init done, up to 2 s; continues on timeout like amdgpu).
2. `RCC_CONFIG_MEMSIZE` (0xde3 dwords) gives the VRAM size in MB. All ones means the device is not responding; zero means the table is in system memory, which is not supported.
3. The binary sits at `vram_size - 64 KB`. If the `0x28211407` signature is not there, `DRIVER_SCRATCH_0/1/2` give the offset and size.
4. VRAM is read through `MM_INDEX` / `MM_INDEX_HI` / `MM_DATA` (same sequence as `amdgpu_device_mm_access`). These are the only registers it writes. The BAR0 aperture cannot be used, since the table is at the end of VRAM, beyond a 256 MB window without resizable BAR.
5. `rdna3_discovery_parse()` checks the signature, both checksums, version and every offset, then extracts all IP blocks (hw id, instance, version, base addresses). Binary header v1/v2 and IP table v2-v4 (32- and 64-bit bases) are handled.

Lookups: `rdna3_ip_find`, `rdna3_ip_base(core, hw_id, instance, idx, &base)` (bases are in dwords: byte address = `(base + reg) * 4`), `rdna3_ip_count`, `rdna3_ip_get`. The driver logs every IP at start (`log stream --predicate 'eventMessage CONTAINS "RDNA3"'`) and `rdna3ctl ip` prints the table; please attach that output to bring-up issues.

Failure is not fatal: the driver still loads, `GetIPSummary` returns `kIOReturnNotReady`, and the log shows the error code (-2 no device, -6 not found, -7 corrupt data).

Verified: parser against synthetic binaries (including corrupt/truncated inputs), against a real `vega10_ip_discovery.bin` from linux-firmware (22 IPs, GC base 0x2000), and `load` against a mock GPU. **Not verified on real RDNA 3 hardware**: the register offsets and the VRAM read path are taken from the current amdgpu source and the live read has never run on a card. On first hardware boot compare `rdna3ctl ip` with the catalog table below (see the RX 7800 XT runbook).

## SMU v13
The SMU (System Management Unit, MP1 in IP discovery) runs the power management firmware. Navi 31/32/33 use MP1 v13.0.x and talk to the driver through a three-register mailbox, implemented the way `smu_v13_0.c` / `smu_cmn.c` in amdgpu do it (`driver/smu/rdna3_smu.{c,h}`).

| Register (dword offset in the MP1 block) | Role |
|---|---|
| `MP1_SMN_C2PMSG_66` (0x0282) | message, driver -> SMU |
| `MP1_SMN_C2PMSG_82` (0x0292) | argument, and the result after the SMU answered |
| `MP1_SMN_C2PMSG_90` (0x029a) | response, 0 while busy; `0x1` = OK, `0xfc` busy, `0xfd` prerequisite, `0xfe` unknown, `0xff` failed |

1. The MP1 base address is **not** hard-coded: it is `base[0]` of MP1 instance 0 from IP discovery, so the probe needs discovery to have succeeded and MP1 to be v13 (`RDNA3_E_NOENT` / `RDNA3_E_UNSUPP` otherwise).
2. One message: wait for a non-zero response (the previous message is done), write response = 0, argument, then the message, in that order; poll the response (up to 2000 polls, 1 ms apart); anything but `OK` is `RDNA3_E_REJECT`; then read the argument register. All ones means the device is gone (`RDNA3_E_NODEV`), no answer is `RDNA3_E_TIMEDOUT`.
3. `rdna3_smu_probe()` sends `GetSmuVersion` and `GetDriverIfVersion` (mandatory), then `TestMessage` (expects `arg + 1`) and `GetRunningSmuFeatures{Low,High}` (best effort, only set flags). The result is cached in `rdna3_core_t::smu_info` and exposed read-only through `kRDNA3GetSMUInfo`. The firmware version is `[31:24] program, [23:16] major, [15:8] minor, [7:0] debug`.

Only read-only messages exist in the code, and user space cannot send arbitrary SMU messages. Nothing changes clocks, power limits or SMU features. The mailbox is shared hardware state, so the probe runs once in `Start()` before `RegisterService()`; any later use has to serialise callers.

**It is a hardware write path, so it is opt-in.** The driver only probes when the `RDNA3Bringup` boolean in the IOKit personality (`Info.plist`, default `false`) is `true`; otherwise it logs `SMU probe skipped (read-only mode)`. The switch is a personality property. `GetSMUInfo` returns `kIOReturnNotReady` when the probe did not run or failed. Look at the result with `rdna3ctl smu`, or in the log: `log stream --predicate 'eventMessage CONTAINS "RDNA3: SMU"'`.

Verified: the mailbox protocol ordering, timeouts, rejections, degraded probes and every IP-discovery dependency against a mock MP1 (`tests/test_smu.c`, also clean under ASan/UBSan), and the `SMUInfo` ABI layout on both sides. **Not verified on real RDNA 3 hardware**: the register offsets, the message IDs and the `TestMessage` echo come from the amdgpu source, and the probe has never run on a card. The KEXT glue has not been built in this environment. Please attach the `rdna3ctl smu` output (and `rdna3ctl ip`) to bring-up issues.

## PSP and firmware

`driver/core/rdna3_psp.{c,h}`, `driver/core/rdna3_fw.{c,h}`. The secure OS (SOS) loader follows `psp_v13_0.c` (`psp_v13_0_bootloader_load_sos`). Firmware parsers cover PSP SOS v1/v2, RLC v2.x, RS64 PFP/ME/MEC, MES v1.0 (`mes_firmware_header_v1_0`), IMU, SMU v2.1, SDMA v2.0 (two thread segments), VCN v1.x and DMCUB/DMUB v1.x; see `rdna3_fw_validate()` and `rdna3_fw_parse_dmub()`. Validation is structural (declared size, header/offset/segment bounds, required CRC for SOS, and IP/version checks where applicable); other blobs report CRC32 status but do not require it. The MP0 base is **not** hard-coded: it is `base[0]` of MP0 instance 0 from IP discovery. Register numbers are dword offsets inside the MP0 block from `mp_13_0_0_offset.h`:

| Register | Offset | Role |
|---|---|---|
| `MP0_SMN_C2PMSG_35` | `0x0063` | bootloader status (bit 31 = ready) / load command |
| `MP0_SMN_C2PMSG_36` | `0x0064` | firmware MC address `>> 20` |
| `MP0_SMN_C2PMSG_58` | `0x007a` | SOS firmware version |
| `MP0_SMN_C2PMSG_81` | `0x0091` | SOS sign of life (non-zero = running) |

Sequence:

1. Read `C2PMSG_81`. Non-zero means the SOS is already running (VBIOS autoload or an earlier load); return success without touching anything.
2. Wait for bit 31 in `C2PMSG_35` (bootloader ready).
3. Write `C2PMSG_36 = fw_mc_addr >> 20`, then `C2PMSG_35 = PSP_BL__LOAD_SOSDRV` (`0x20000`).
4. Delay 20 ms, read `C2PMSG_81` as the reference, then poll until it changes. All-ones is `RDNA3_E_NODEV`; no answer is `RDNA3_E_TIMEDOUT`.
5. Read the version from `C2PMSG_58` and cache the state in `RDNA3PSPInfo`.

The firmware destination must be 1 MB aligned (the PSP reconstructs `C2PMSG_36 << 20`) and the payload at most 1 MB.

### Where the SOS has to live

Before the GMC/GART is programmed the PSP can only read **VRAM through the MC aperture**, so the payload is staged through BAR0:

- The driver runs `rdna3_gmc_probe_aperture()` after IP discovery and before the PSP probe. It is read-only: it resolves MMHUB through IP discovery, reads `MC_VM_FB_LOCATION_BASE`, and records
  - `vram_fb_start = (MC_VM_FB_LOCATION_BASE & 0xFFFFFF) << 24` (the MC address of VRAM offset 0), and
  - `vram_visible = min(BAR0 size, VRAM size)`.

  This is the same `fb_start` amdgpu uses (`mmhub_v3_0_get_fb_location`), and `C2PMSG_36` receives `fb_start + vram_offset`, matching `amdgpu_bo_fb_aper_addr()`.
- The BAR0 window offset is the **VRAM offset** (`vram_offset`), not an MC address. `rdna3_psp_load_vram()` copies the SOS payload there with 32-bit `MemoryWrite32`, reads the first and last dword back (which also flushes posted writes), then boots from `fb_start + vram_offset`.
- Bounds: the payload (rounded up to a dword) must fit in `vram_visible`, the MC address must be 1 MB aligned, and the BAR0 offset must stay in the 32-bit window. On a 256 MB BAR this limits staging to the first 256 MB of VRAM; a large/Resizable BAR exposes the whole card.
- Choose a region the firmware and driver leave alone. `rdna3_gmc_probe_aperture()` does not reserve it for you.

Example (Navi 32, BAR0 capped at 256 MB): `rdna3ctl fw psp_13_0_10_sos.bin 0x08000000` stages the SOS at VRAM offset 128 MB; the resulting MC address is `fb_start + 0x08000000`, which is 1 MB aligned. Offsets below 1 MiB are rejected, and the destination is checked against active DCN scanout surfaces before copying.

### User-space loading

The card-specific PSP SOS file (Navi31: `psp_13_0_0_sos.bin`; Navi32: `psp_13_0_10_sos.bin`; Navi33: `psp_13_0_7_sos.bin`) is bundled in `RDNA3Driver.kext/Contents/Resources` together with the rest of the Navi firmware set (sources in `driver/kext/Resources`). The host can also stage it manually: allocate a 2 MB DMA slot (`kRDNA3AllocDMA`), map it (`IOConnectMapMemory64`), and write the complete `.bin` at offset 0. Then either selector boots it:

| Selector | Call | Destination |
|---|---|---|
| `kRDNA3LoadFirmwareVram` (11, **preferred**) | `scalarInput = { slot, size, vram_offset }` | VRAM through BAR0; the PSP reads `fb_start + vram_offset` |
| `kRDNA3LoadFirmware` (10, fallback) | `scalarInput = { slot, size }` | the DMA slot's system IOVA (may be unreadable before GART) |

`rdna3ctl fw <file.bin> [vram-offset]` uses selector 11 when an offset is given (`0x...` or decimal) and selector 10 otherwise; the Rust API is `Device::load_sos_vram(blob, offset)` / `Device::load_sos(blob)`.

In both cases the driver parses the image, requires `size_bytes == file length`, finds the SOS descriptor (v1 legacy or v2 packed `fw_type == 1`), checks the standard CRC-32 over `[32, size_bytes)`, and only then touches the hardware. For the VRAM path it copies the payload out of the DMA slot into BAR0 and zero-pads the final dword; nothing is read from disk in the driver and no private staging buffer is allocated. `kRDNA3GetPSPInfo` returns the result (`fwMcAddr`, size, version, flags).

**Caveat:** the VRAM path is implemented and tested against a mock BAR0, but the safe offset depends on the card. Start with a high, otherwise unused 1 MB-aligned offset that still fits inside the BAR0 window, and make sure the VBIOS framebuffer/display region is not touched. Please report the PCI ID and BAR0 size so the catalog and a default offset can be pinned.

### Firmware catalog

`rdna3_fw_catalog_for(vendor, device)` maps the supported PCI IDs to the expected IP versions and the linux-firmware names:

| PCI ID | Family | SOS | SMU | GC | SDMA | VCN |
|---|---|---|---|---|---|---|
| `0x744C` | navi31 | `psp_13_0_0_sos.bin` | `smu_13_0_0.bin` | `gc_11_0_0_*` | `sdma_6_0_0.bin` | `vcn_4_0_0.bin` |
| `0x747E` | navi32 | `psp_13_0_10_sos.bin` | `smu_13_0_10.bin` | `gc_11_0_3_*` | `sdma_6_0_3.bin` | `vcn_4_0_0.bin` |
| `0x7480`, `0x7483` | navi33 | `psp_13_0_7_sos.bin` | `smu_13_0_7.bin` | `gc_11_0_2_*` | `sdma_6_0_2.bin` | `vcn_4_0_4.bin` |

**Note:** the rows follow the firmware/IP versions used by amdgpu/linux-firmware. Navi33 PSP/SMU 13.0.7 is now cross-checked against the published firmware catalog; still verify actual per-card IP discovery output before loading blobs. Navi32 uses GC 11.0.3, which the GMC code accepts. They are still only a fallback: trust the IP discovery table printed by `rdna3ctl ip` when choosing firmware files, and please report mismatches.

`gc_*_*_*` expands to `_rlc`, `_mec`, `_pfp`, `_me`, `_mes_2` (MES scheduler), `_mes1` (MES KIQ) and `_imu` (`rdna3_fw_file_name()`). DMUB is selected separately from the DMU revision as `dcn_3_2_<revision>_dmcub.bin` (3.2.0 and 3.2.1 are bundled). The IP discovery table is the runtime authority; the table is the fallback and documents the bundled linux-firmware files. All 34 blobs in `driver/kext/Resources/` are checked by `tests/test_fw_resources.c` (header format, offset bounds, CRC where required, filename vs header IP version, and catalog completeness for Navi 31/32/33).

### Start order and cleanup

`Start()` runs IP discovery -> VRAM aperture probe and, in bring-up mode, PSP probe -> GMC -> SMU -> rings and IH (`InitRings()`). The PSP probe is read-only; if the SOS is not running, GMC and SMU are skipped and `Start()` still succeeds in read-only mode. A successful `kRDNA3LoadFirmwareVram` / `kRDNA3LoadFirmware` runs the deferred GMC/SMU stages once. Probe failure on the PCI device now closes and releases the `IOPCIDevice` before returning.

**Not verified on real RDNA 3 hardware.** The register offsets, protocol, and CRC coverage are taken from amdgpu and a Navi31 `psp_13_0_0_sos.bin` sample; the loader has only run against a mock MP0 and a mock BAR0. The safe VRAM offset, the BAR0 size, and whether the PSP accepts the staged address still have to be confirmed on a card.

## GMC and GPUVM
`driver/gmc/rdna3_gmc.{c,h}`, `rdna3_vm.{c,h}`, `driver/core/rdna3_rebar.{c,h}`. The sequence follows amdgpu `gmc_v11_0.c` and the `gfxhub_v3_0(_3)` / `mmhub_v3_0(_2)` files; register offsets (`rdna3_gmc_regs.h`) are generated from the amdgpu `asic_reg` headers and bases come from IP discovery. Supported: GC 11.0.0 / 11.0.2 / 11.0.3 with MMHUB 3.0.0 / 3.0.2; anything else is refused before the first write.

| GPU address range | Content |
|---|---|
| `FB_LOCATION_BASE` + VRAM size | VRAM aperture, left where the firmware put it; also the system aperture |
| AGP | disabled |
| top of the lower 47 bits (512 MB) | GART: VMID 0, flat table |
| VMID 1..7 | per-process 4-level, 4 KB page tables (VMID 8..15 are left to MES) |

All page tables and the dummy (fault) page are in system memory. TLB invalidation uses engine 17 on both hubs, with the semaphore on MMHUB. Setup runs only with `RDNA3Bringup` = true; `rdna3ctl gmc` shows the result. The RDNA3 user client cannot create VMs or map memory; the N48N (RADV) client can (`BoCreate`, `GemVa`).

**Resizable BAR.** BAR0 and the ReBAR capability are read and logged, and `rdna3_gmc` reports how much VRAM the CPU can reach. `rdna3_rebar_resize()` exists and is tested. The KEXT shim now provides a gated `bar_reassign` HAL callback and a gated resize path (`RDNA3Bringup` + `RDNA3RebarResize` + `RDNA3RebarMB`), disabled by default. The kext callback only re-affirms the current BAR0 base after size programming and does not relocate BARs; platform/firmware must provide a large enough window. Enable Resizable BAR / Above 4G Decoding in the firmware setup as the safe default.

**VRAM/VM extensions (no HW validation).** `rdna3_vm` supports PRT/sparse mappings (`RDNA3_VM_PRT` / `RDNA3_PTE_PRT`), used by the N48N GemVa path. The VRAM allocator adds range-limited allocation (`rdna3_vram_alloc_range`) and GMC exposes `rdna3_gmc_vram_alloc_visible()` plus `rdna3_gmc_vm_map_vram_visible()` for scanout/WSI-visible VRAM scenarios (bounds/visibility checked; no display HW programming).

**Not verified on real hardware.** Tested only against a mock register file. In particular:
- The default page for out-of-aperture accesses is a VRAM page 64 MB below the end of VRAM. Nothing confirms that the firmware leaves it free; override with `rdna3_gmc_config_t::scratch_vram_offset`.
- The GFXHUB may be powered off until the PSP/RLC firmware is loaded; init then fails with `RDNA3_E_NODEV`.
- CPU writes to the page tables assume coherent DMA memory (x86).

## Interrupts

The GPU raises one MSI/MSI-X vector and describes the cause in the IH (interrupt handler) ring in system memory. The pieces:

- `rdna3_ih` (C core, host-tested): programs IH ring 0 in OSSSYS plus the NBIF interrupt control (sequence and bit positions from amdgpu `ih_v6_0.c`, `nbio_v4_3.c`, `osssys_6_0_0` / `nbio_4_3_0` headers), drains the ring and dispatches each 32-byte vector to handlers registered per `(client id, source id)`. It handles ring wrap-around, ring overflow (skip to the oldest surviving vector, pulse `WPTR_OVERFLOW_CLEAR`) and bounds the work per call (`RDNA3_IH_MAX_BATCH`). Counters are kept in `rdna3_ih_stats_t`.
- Default handlers (`rdna3_ih_install_default_handlers()`): CP end-of-pipe from the graphics ME sets `kRDNA3RingFlagIrq` on the GFX ring; CP bad-opcode / privileged-register / privileged-instruction faults also set `kRDNA3RingFlagHung`; GPUVM page faults from the GFXHUB and MMHUB are decoded (address, VMID, PASID, hub) and counted.
- KEXT: `RDNA3Driver::InitIH()` attaches an `IOInterruptEventSource` on the driver workloop, installs handlers, maps the IH ring (GART when GMC is ready), and only then enables the ring. `InterruptOccurred()` calls `rdna3_ih_process()` and logs faults (rate limited). Rings attach to the shared vector through the HAL `irq_create` callback once the IH is up. `stop()` and `GPURecovery()` tear the IH down in the reverse order (ring, interrupt source, GART mapping, memory) and `GPURecovery()` brings it back.

Everything runs on the default dispatch queue (`Start`, `Stop`, user-client methods and `InterruptOccurred`), which is why none of it takes a lock.

The IH is only set up in bring-up mode (`RDNA3Bringup`), because enabling it writes registers. Without a message-signalled vector the driver logs it and keeps the rings polled.

**Ring addressing.** With the GMC initialised, the ring (and the write-pointer writeback that follows it) is mapped into the GART and the IH uses GPU virtual addresses (`MC_SPACE` 4), as amdgpu does when the firmware is loaded by the PSP. Without the GMC the IH falls back to bus addresses and sets `IH_CHICKEN.MC_SPACE_GPA_ENABLE`; amdgpu only does that for directly loaded firmware, so treat that path with suspicion on real hardware.

**Implemented in this revision (core + KEXT wiring, host-tested):** IH ring 1 (retry) init/program/drain/teardown alongside ring 0; doorbell RPTR support (`rdna3_ih_init()` accepts a non-zero doorbell index and programs `IH_DOORBELL_RPTR`). When a valid BAR2 doorbell mapping is present the RPTR is written to the BAR2 slot; MMIO RPTR is always published as a safe fallback and fallback/diagnostic flags are exposed in stats. Retry page-fault handling uses a software CAM: `ack` snapshots+W1C-clears VM_L2 fault status for the reporting hub and also reads/clears the peer hub (GFXHUB+MMHUB both covered), records a pending CAM entry (deduped by hub/vmid/pasid/addr/node to protect against repeated processing), and `replay`/`clear` complete or discard CAM bookkeeping. Storm/flood throttling uses batch threshold counters plus KEXT-side notification cooldown/backpressure (floody EOP/SDMA/MES events dropped during storm cooldown; fault/overflow/reset/recovery remain coalesced by counter). SDMA and MES interrupt handlers record source identity (SDMA instance/client, MES source). Userspace event contract: legacy `kRDNA3MessageEop` plus packed `kRDNA3MessageEvent` (`RDNA3_EVT_*` in `common/RDNA3Shared.h`) for EOP/fault/reset/recovery/overflow/storm/IRQ; see `docs/events.md`.

**Recovery.** `kRDNA3RecoverSource(kind, instance)` performs source-specific recovery: CP/GFX -> targeted GFX soft reset only; SDMA -> soft reset + restart of the selected SDMA instance only; MES -> targeted MES stop/restart of the MES scheduler path only (no GFX/SDMA/GMC reset), with PSP reload when boot info is available. Recovery emits `RDNA3_EVT_RESET`/`RDNA3_EVT_RECOVERY` notifications.

**Still not implemented / limited.** Full hardware retry CAM programming (ASIC-specific CAM index/replay registers) is not implemented; software CAM is a safe bookkeeping model. MES queue-level reset is not implemented (MES recovery restarts MES scheduler path). Doorbell mode still depends on a valid BAR2 mapping for BAR2 writes; MMIO RPTR publish remains the fallback. Statistics are exposed through `kRDNA3GetIHStats` (`RDNA3IHStats` / `IhStats` in Rust; `rdna3ctl ih`); it returns `kIOReturnNotReady` until the IH is initialized.

**Not verified.** The register programming has only been run against a mock register file in `tests/test_ih.c` and C host tests. The KEXT interrupt side (`InitIH`, `InterruptOccurred`) and source-specific recovery paths have not been built or run on hardware; in particular MSI/vector selection on a PCIe GPU is untested.

## DCN 3.2 display

`driver/dcn/rdna3_dcn.{c,h}`, registers in `rdna3_dcn_regs.h` (generated/extended from amdgpu `dcn_3_2_0` / `dcn_3_2_1` headers). The DCN base is base index 2 of the DMU block (hw id 271) from IP discovery; DCN 3.2.x is required, anything else is `RDNA3_E_UNSUPP`.

**What it is.** A DCN 3.2 bring-up/display module with a safe boot-framebuffer reuse path and bringup-gated programming paths. It is not a full amdgpu DC stack (cold DP path is partial and untested; no DPP/OPP/HUBBUB pipeline).

- `rdna3_dcn_probe()` is read-only. For each of the 4 pipes it reads OTG timing, HUBP surface state (pixel format, viewport, pitch, 48-bit primary/meta surface address) and tiling/DCC layout. With GMC aperture probe done, the surface is translated to a VRAM offset (`surface_mc - fb_start`). `cpu_visible` is reported only for linear, non-DCC surfaces whose full span fits inside BAR0.
- `rdna3_dcn_set_scanout()` remains the safe fallback write path for an already-running pipe: sets `SURFACE_UPDATE_LOCK`, writes `PRIMARY_SURFACE_ADDRESS_HIGH` then low, releases lock (also on write failure). Linear surfaces keep full-span aperture/reservation checks; tiled/DCC surfaces are treated as unknown-span.
- `rdna3_dcn_page_flip()` / `rdna3_dcn_get_flip_status()` provide the stable scanout path with software flip bookkeeping and optional wait for SURFACE_FLIP_PENDING clear.
- `rdna3_dcn_get_vblank()` / `rdna3_dcn_wait_vblank()` provide polled vblank/status readback (`OTG_STATUS`/`OTG_STATUS_POSITION`) and a software vblank edge counter.
- `rdna3_dcn_set_mode()` is a minimal bringup-gated modeset path (`RDNA3_DCN_BRINGUP_MODESET`): validates a linear target, programs OTG totals/blank/sync, HUBP viewport/format/pitch/linear tiling/DCC-off config, writes primary address under update lock, unblanks HUBP and enables OTG master.
- `rdna3_dcn_disable_pipe()` blanks HUBP and clears OTG master enable (bringup-gated).
- `rdna3_dcn_hpd_read()` reads HPD sense/control registers (read-only; register offsets are UNVERIFIED).
- `rdna3_dcn_list_outputs()` exposes a logical output map (AUX/HPD/pipe slots) for multiple pipes/outputs; connected state is best-effort (HPD sense / active pipe).
- With `RDNA3Bringup` + `RDNA3PSPLoad` + `RDNA3PSPLoadAll` the kext loads SMU, SDMA, CP, MES, IMU, RLC and VCN firmware through the PSP (`rdna3_psp_load_all()`): TOC, TMR, images, `AUTOLOAD_RLC`, then a wait for the RLC bootloader. Files come from `Contents/Resources`, bundled from `driver/kext/Resources` (linux-firmware, Navi31/32/33). Then `StartFirmware()` programs the NBIO 4.3 doorbell routing, boots both MES pipes and creates their command queues (`rdna3_mes_hw_init()`: KIQ HQD, MAP_QUEUES, SET_HW_RESOURCES, scheduler status query), starts PFP/ME/MEC and runs fence tests on the GFX ring and SDMA0. Missing: VCN, GFXOFF/power management, restart after sleep. Direct uploads are refused afterwards. Not run on hardware. If the VBIOS did not leave the PSP SOS running, `Start()` defers GMC/SMU/rings/firmware; a successful user-space SOS upload (`kRDNA3LoadFirmwareVram` / `kRDNA3LoadFirmware`) calls `CompleteDeferredBringup()`, which runs GMC, the full PSP load when enabled, SMU, DMUB when enabled, rings and `StartFirmware()`. `tests/test_fw.c` covers malformed SMU v2.1, SDMA v2.0, MES v1.0 and DMCUB/DMUB v1.x headers.
- `rdna3_dcn_dmub_boot()` backdoor-loads CW0/CW1, maps VBIOS (CW3) and inbox1 (CW4) and releases DMCUB; the caller allocates and fills the windows. `rdna3_dcn_dp_enable()` then runs MPC, pixel clock, encoder, PHY, link training and stream enable. `rdna3_dcn_dccg_set_dppclk()`, `rdna3_dcn_hubbub_set_watermarks()`, `rdna3_dcn_dpp_setup()` and `rdna3_dcn_opp_setup()` configure a 1:1 ARGB8888 pipe; clock frequencies and watermark times are supplied by the caller. Missing: DML (watermark values, HUBP DLG/TTU/RQ), global DISPCLK/DPPCLK setup through the SMU, power gating, HDMI. None of it has run on hardware.
- In the kext, `RDNA3Bringup` + `RDNA3DMUBLoad` load `dcn_3_2_N_dmcub.bin` (bundled in `Contents/Resources`; both DCN 3.2.0 and 3.2.1 revisions are included) and a copy of the VBIOS from VRAM offset 0 into visible VRAM, then boot DMUB. With `RDNA3PSPLoad` the image goes through the PSP (`GFX_FW_TYPE_DMUB`) for authentication and CW0/CW1 are left to the PSP; a rejection stops the load. Restarting DMCUB may drop the boot display.
- `rdna3_dcn_dccg_init()` is a bringup-gated minimal DCCG clock gate enable (`RDNA3_DCN_BRINGUP_DCCG`).
- `rdna3_dcn_aux_transfer()` / `rdna3_dcn_dpcd_read()` / `rdna3_dcn_edid_read()` provide bringup-gated DP AUX/DPCD/EDID readback (`RDNA3_DCN_BRINGUP_LINK`).
- `rdna3_dcn_link_train_dp()` is a bringup-gated minimal DP link-training state machine over DPCD/AUX (CR/EQ/training-off writes). PHY register programming is board-specific and unverified.

- `rdna3_dcn_modeset_sm()` is a software DCN state machine for mock bring-up: validates mode, computes conservative DML-like watermarks/timing/clock requirements, applies DISPCLK/DPPCLK through a mockable SMU clock interface (`rdna3_dcn_clock_if_t`), programs DCCG/DPP/OPP/MPC/HUBBUB/HUBP/OTG, commits state, and rolls back on failure (no half-configured committed state).
- `rdna3_dcn_atomic_flip_sm()` adds atomic flip state with tearing protection (rejects pending flip when not waiting), optional vblank wait/timeout, and recovery to last known good surface on timeout/error.
- `rdna3_dcn_dp_cold_bringup_sm()` / `rdna3_dcn_hdmi_cold_bringup_sm()` wrap DP/HDMI bring-up with DCN state updates and error handling; HDMI is a mock/software path (no real HDMI PHY programming).
- `rdna3_dcn_hotplug_irq_handle()` ingests HPD IRQ/poll events into output state (connected/disconnected counters, IRQ status). Cursor/plane helpers keep software state; cursor HW MMIO remains UNVERIFIED/UNSUPP.
- N48N scanout/scanoutX can bind to the DCN state machine (`rdna3_n48n_scanout_bind_dcn_sm()` / `rdna3_n48n_scanoutx_bind_dcn_sm()`): acquire/register/present/status/release update DCN state and present uses atomic flip/recovery path.

All hardware write paths are gated by explicit `RDNA3_DCN_BRINGUP_*` flags (no implicit writes). Probe/readback and boot-framebuffer reuse remain available without bringup flags.

Verified: mock register-file tests (`tests/test_dcn.c`): probe/readback, lock/HIGH/LOW/unlock ordering, scanout conflicts, tiling/DCC handling, modeset programming, DMUB boot sequence, AUX/DPCD/EDID, link training, DCCG, page flip status, polled vblank edge/timeout behavior, HPD read, output enumeration, pipe disable, DCN SM modeset/invalid-mode/timeout-recovery/hotplug/repeated modeset. N48N integration test (`tests/test_n48n.c`) verifies scanout present reaches DCN SM and DCN error recovery leaves no half-configured state. Real hardware behavior is unverified (clock/power gating, SMU clock programming, DMUB SRAM/window requirements, AUX/HPD offsets, PHY/link training, HDMI PHY, atomic vblank/IRQ).

## MES (GC 11.0)

driver/core/rdna3_mes.c/h implements a mock-hardware MES bring-up path for GC 11.0:
- firmware load (mes_firmware_header_v1_0), scheduler ring + writeback + scheduler context allocation;
- optional KIQ (pipe 1) ring/doorbell allocation;
- pipe 0 boot via CP_MES backdoor (MINSTRET proof), and pipe 1 boot when KIQ is configured;
- SET_HW_RESOURCES (opcode 0) with IP-discovery bases and GMC-derived VMID masks/paging fields;
- SET_SCHEDULING_CONFIG (opcode 1);
- scheduler MQD allocation and SET_HW_RESOURCES_1 (opcode 19);
- log buffer allocation/readback and SET_LOG_BUFFER (opcode 9);
- ADD_QUEUE/REMOVE_QUEUE with DMA-slot/VMID/doorbell/page-table validation and per-VMID queue removal helper.
- Compute queue helper path (mock-tested): `rdna3_mes_computeq_*` allocates/maps MQD+ring+WB, initializes a v11-style MQD, maps queue via MES `ADD_QUEUE`, emits PM4 and rings doorbell, and waits for WB fence completion. N48N COMPUTE submissions can be routed through a compute queue emitter (`rdna3_mes_computeq_emit_adapter`). No HW validation.

The KEXT LoadGCFirmware MES path loads firmware, initializes pipe0/KIQ rings and doorbells, configures VMID masks from GMC, boots MES, then submits scheduling/resources/log setup packets. See docs/MES_BOOT.md for details and limitations.

## N48N (RADV) backend
driver/native/rdna3_n48n.c is the kernel side of RADV's Darwin connection: the KEXT's RDNA3NativeClient forwards ExternalMethod calls to rdna3_n48n_call() and maps BOs through clientMemoryForType / CopyClientMemoryForType. `driver/native/navi48_native_abi.h` contains the full upstream ABI 1.11 contract, not the subset this server implements.

Implemented selectors in the portable core: Hello (0), QueryInfo (1), ReadRegs (2), BoCreate (3), BoFree (4), GemVa (5, map/unmap), Ctx (6), Submit (7), WaitSeq (8), and BoImportHost (21). Hello reports ABI minor 9 when the client requests minor reporting. Scanout/DAL/mode/Metal-nub/instance-2 scanout selectors remain `RDNA3_KR_UNSUPPORTED`.

**Memory.** GTT BOs are contiguous system-memory DMA allocations (`rdna3_table_alloc`). VRAM-domain BOs are allocated from the minimal physical VRAM allocator (`driver/gmc/rdna3_vram.c`) when GMC/VRAM is ready; allocator state is initialized in `rdna3_gmc_init()` using VRAM aperture/visible VRAM size and reserves low 1 MiB (VBIOS/firmware guard), the GMC scratch page, and any active DCN scanout reserved ranges reported in `core->vram_reserved[]` (plus optional configured reservations). VRAM BOs are mapped as VRAM PTEs (no `RDNA3_VM_SYSTEM`) with `fbOffset + vram_offset`; GTT BOs keep the existing system-memory mapping path. VRAM BOs are CPU-mappable only when the full range is inside visible VRAM and a BAR0 CPU mapping is provided (`rdna3_gmc_vram_cpu_ptr()`); otherwise CPU mapping is not exposed.

**Host import.** `BoImportHost` imports caller-owned host pages as SYSTEM BOs when an importer callback is wired (`rdna3_n48n_importer_t`). The core validates 4KB alignment, size bounds (1 page..64 MiB), per-client import cap, GPU VA/flags for immediate mapping, and page ownership/lifecycle through pin/unpin. Imported BOs are mapped per-page (discontiguous page IOVAs supported) and unpinned on free/close.

**PRT/sparse.** `GemVa` accepts `N48N_VM_PAGE_PRT`; VM PTEs carry `RDNA3_PTE_PRT` (`RDNA3_VM_PRT` mapping flag). This provides sparse/partially-resident mapping support in the VM/N48N path (no HW validation).

Compute/SDMA/VCN queue routing is supported at the N48N ABI level where emitters are registered: Submit accepts GFX/COMPUTE (GFX PM4 IB packets) and SDMA (SDMA v6.0 IB packets: 6-DW INDIRECT with VMID, 8-DW-aligned ring emission, 64-bit FENCE pair) when a matching queue emitter is registered; VCN queue IDs are validated but packet wrapping is not implemented in this portable core. Legacy open registers GFX/0/0. KEXT/DEXT `OpenNative()` also registers an SDMA0 emitter when an SDMA ring is initialized/started. QueryInfo reports VRAM totals from GMC (visible/above-BAR0 split) and reports GTT as the 384 MiB system heap (256 MiB per-BO cap).
**Submission.** `RDNA3Driver::InitRings()` allocates the GFX ring and maps it through the GART in bring-up mode; `OpenNative()` wires `rdna3_gfx_ring_emit()` into `rdna3_n48n_open()`. Submit builds PM4 `INDIRECT_BUFFER`/`RELEASE_MEM` packets and calls emit, which publishes the writeback pointer and rings the GFX doorbell. Submit answers NotReady when no ring callback exists or while the CP is not enabled (`rdna3_gfx_start()` has not succeeded), and NoResources when the ring is full. `rdna3_gfx_start()` requires RLC/PFP/ME/MEC loaded.

**Firmware.** Current linux-firmware `gc_11_0_0_pfp/me/mec.bin` are RS64 (v2.0) images and are loaded by the RS64 direct loader (see Queue bring-up status). Whether the CP actually runs after it has not been tested on hardware.

**Not verified.** The server is host-tested against a mock GPU (`tests/test_n48n.c`, and `tests/mesa_loopback.c` through Mesa's own `ac_darwin_kext.c` with `make test-mesa MESA_DIR=/path/to/patched/mesa`). The RADV macOS backend and the KEXT compile on macOS (RADV as an x86_64 `libvulkan_radeon.dylib` plus ICD manifest), but neither has been loaded on a real GPU, and the register/firmware sequences, canned device info and IOKit glue are unvalidated on a real card.

## AIR to SPIR-V shader translator

`runtime/src/shader/` (compiled with the Cargo `accel` feature) is a strict, minimal lowerer from textual LLVM IR to SPIR-V 1.3. It is not a Metal AIR frontend, has no stage-interface or descriptor-metadata lowering, and is not connected to `runtime/metal_plugin/` or the GPU submission path.

The `shader::compile(input, stage, scratch)` pipeline:

1. Textual UTF-8 input passes through; LLVM bitcode (raw magic or wrapper) is disassembled with `llvm-dis` into a unique temporary file under a scratch directory.
2. AIR metadata is parsed with a strict allowlist. Stage declarations accepted: `!air.vertex/fragment/kernel = !{!"name"}` and the real compute-kernel form `!air.kernel = !{ptr @name, !arg0, ...}` (with referenced arg metadata nodes for the supported subset). Harmless module metadata lines `!llvm.ident`, `!llvm.module.flags`, `!air.version`, `!air.language_version`, `!air.compile_options`, `!air.source_file` and numbered metadata nodes (`!N = ...`) are ignored. Unknown `!air.*` metadata and any other LLVM metadata line remain errors.
3. The remaining textual LLVM IR is parsed by a strict subset parser. Unsupported types, metadata, attributes, instructions, calling conventions, globals, initializers and CFG shapes are errors, never skipped or replaced with zeros. For the real-AIR kernel subset, a narrow set of inert attributes is tolerated (`local_unnamed_addr`/`unnamed_addr`, `#N` function attr groups and `attributes #N = { ... }` lines; parameter attrs `nocapture`, `noundef`, `readonly`, `readnone`, `writeonly`, `nonnull`, `noalias`, `signext`, `zeroext`, `immarg`, `align N`, and AIR buffer marker strings). Unknown attributes/suffixes are still rejected.
4. SPIR-V 1.3 words are emitted.
5. The module is written to a unique temporary `.spv` file and checked with `spirv-val`. A missing validator or a validation failure fails compilation. Validation is core SPIR-V 1.3, not a Vulkan target-environment or GPU check. The host `accel` tests skip tool-dependent validation when `spirv-val` is absent, but `shader::compile` itself requires `spirv-val` (and `llvm-dis` for bitcode) on `PATH`.

**Supported IR subset**

- Types: `void`, `bool`/`i1`, `i8`, `i16`, `i32`, `i64`, `float`, `double`, `half`, opaque `ptr` (default or `addrspace(1/2/3)` where globals require it), literal/named structs, arrays, and 2???????4 component vectors. Pointers are usable only through globals, `alloca`, GEP and load/store operands; pointer parameters, returns, phis and pointer-to-scalar or address-space-changing conversions are rejected (the default-address-space identity `bitcast ptr %p to ptr` is accepted).
- Functions: non-entry functions with non-pointer parameters/returns and calls between defined functions (emitted in callee-first order). Recursion, calls to declarations/intrinsics, pointer signatures and unknown attributes remain rejected. An optional `fastcc`/`ccc` prefix on a call is accepted; a narrow set of inert linkage/attr tokens is tolerated for real AIR (`dso_local`/`internal`/`private`/`hidden`, `local_unnamed_addr`/`unnamed_addr`, `#N` groups). Unused `declare` signatures are only parsed and validated (no attribute groups).
- Entry point: must be `void ()` for the baseline path. `vertex` emits `Vertex`, `fragment` emits `Fragment` with `OriginUpperLeft`, and `kernel` emits `GLCompute` with fixed `LocalSize 1 1 1`. The SPIR-V 1.3 entry-point interface list is empty unless the minimal AIR kernel-arg subset below is used.
- Minimal real-AIR compute kernel subset (after manual/external `metal` -> `llvm-dis`): `!air.kernel` may be either `!{!"name"}` or the real form `!{ptr @name, !0, ...}`. Supported arg metadata nodes referenced by that form are:
  - `air.buffer` with `air.location_index <i32>` (optional access tag `air.read`/`air.read_write`/`air.write` accepted; descriptive fields like `air.arg_type_name`/`air.arg_name`/`air.arg_type_size`/`air.address_space` are ignored). The LLVM param must be `ptr addrspace(1)` (or `addrspace(2)`). The buffer is lowered as a `StorageBuffer` block `{ RuntimeArray<Elem> }` at `DescriptorSet 0`, `Binding = location_index`; the element type is inferred from a typed GEP/load/store using that parameter.
  - `air.thread_position_in_grid` (scalar). The LLVM param must be `i32` or `i64`; it is lowered to `GlobalInvocationId.x` (Input builtin, `vec3<u32>` loaded and component 0 extracted/converted).
  Kernel arg indices must be contiguous `0..N-1` and match the function parameter list 1:1. Unsupported AIR arg kinds/metadata fields are rejected. Only compute kernels are supported; no threadgroup builtins, no textures/samplers, no indirect/argument buffers, no stage I/O.
- Globals: `addrspace(0)` ???????? `Private`; `addrspace(1)` and `addrspace(2)` ???????? `StorageBuffer` at `DescriptorSet 0` with sequential `Binding 0..N-1` in global declaration order; `addrspace(3)` ???????? `Workgroup`. Only `zeroinitializer` and `undef` initializers are accepted; constant globals, non-zero initializers, `null`, `poison` and unsupported address spaces are rejected. Private `zeroinitializer` becomes `OpConstantNull`; StorageBuffer and Workgroup initializers are ignored (descriptor contents come from the bound resource and Workgroup memory starts undefined). Binding numbers are not read from AIR metadata.
- Storage layout: explicit `Offset`/`MemberDecorate` and `ArrayStride` decorations are computed for supported scalar/vector/array/struct storage (std430-style, with `bool` as 4 bytes). Each StorageBuffer global is wrapped in a one-member `Block` struct; there are no uniform-buffer, push-constant, sampler, texture or image types.
- Instructions: integer `add`/`sub`/`mul`/`udiv`/`sdiv`/`urem`/`srem`/`and`/`or`/`xor`/`shl`/`lshr`/`ashr`/`neg`, floating `fadd`/`fsub`/`fmul`/`fdiv`/`frem`/`fmod`/`fneg`, `icmp`/`fcmp`, `select`, `trunc`/`zext`/`sext`/`fptrunc`/`fpext`/`sitofp`/`uitofp`/`fptosi`/`fptoui`, scalar `bitcast`, default-address-space pointer identity `bitcast`, entry-block `alloca`, `getelementptr` (constant zero first index; array/struct traversal only; no vector GEP), non-volatile/non-atomic `load`/`store` (optional power-of-two `align N` hint accepted), calls, `ret`, `br` and `switch` on `i32`.
- Comparisons: integer `eq`/`ne`/signed and unsigned relational predicates map to the corresponding `OpIEqual`/`OpINotEqual`/`OpSLessThan`... opcodes; `i1` uses logical equality. Floating predicates cover the ordered/unordered comparisons; `ord`/`uno` use NaN self-probes and logical combine because `OpOrdered`/`OpUnordered` require the Kernel capability. `fcmp true`/`false` emit boolean constants.
- Integer signedness: textual LLVM integers are stored as canonical signed SPIR-V integers. Operations requiring unsigned operands or results (`udiv`, `urem`, unsigned comparisons, `zext`/`trunc`, `lshr`, `shl`, `uitofp`, `fptoui`) transiently bitcast to unsigned SPIR-V widths and back so phis/selects/calls stay type-consistent.
- Control flow: reducible structured CFGs with reachable blocks, structured selections (`OpSelectionMerge`) and natural loops (`OpLoopMerge`, including nested loops). Self-loops, irreducible loops, loops without exits, multiple loop exits, unreachable blocks, phis after non-phi instructions, switch in a loop header, dynamic/out-of-entry-block `alloca`, recursion and malformed edges are rejected. `spirv-val` is the final backstop for CFG/phi shapes the emitter cannot express (for example a conditional loop latch that also targets the loop exit); `shader::compile` fails if validation rejects the module.
- Capabilities are emitted on demand: `Shader`, `Int8`, `Int16`, `Int64`, `Float16`, `Float64`; the module uses `Logical`/`GLSL450`.

**Metal AIR / hardware gaps**

- Real Metal AIR bitcode contains argument-buffer and buffer/texture/sampler binding metadata, stage input/output attributes, many builtins, interpolation, vertex layouts and other `!air.*` metadata. This translator now accepts only the minimal documented compute-kernel subset above (`air.buffer` + `air.thread_position_in_grid` args, plus a few harmless module metadata lines); it still rejects everything else and is not a general Metal AIR frontend.
- No stage Input/Output variables are emitted for the baseline path (entry interface list is empty). For the minimal AIR kernel-arg subset only `GlobalInvocationId` is emitted as an Input builtin. Still no vertex attribute/fragment output layout, no render-target or compute workgroup-size specialization beyond fixed `LocalSize 1 1 1`, no textures/samplers/images, no atomics/barriers/MSL intrinsics, no vector arithmetic/matrices, no threadgroup builtins, and no pointer variables/phis/calls.
- AIR buffer-arg lowering limitations: element type must be inferrable from a typed GEP/load/store using the parameter; buffer access is the direct element-pointer pattern (GEP from the buffer param with a dynamic/constant element index). No nested/struct runtime-array inference beyond the typed element itself, no pointer aliasing/phi/call of buffer params, no non-kernel entry params.
- Bindings are synthetic sequential `DescriptorSet 0` bindings for ordinary globals; for the real-AIR kernel-arg buffer subset the binding comes from `air.location_index` (also `DescriptorSet 0`). Not Metal argument-buffer tables. The module has not been loaded by a Vulkan driver/Mesa, translated to PM4, or executed on RDNA 3 hardware. The translator is not connected to the GPU execution path automatically. Host validation only checks `spirv-val` with whichever LLVM/SPIRV-Tools version is on `PATH`; 8/16-bit storage capabilities and Vulkan target-environment constraints remain unverified.

## Metal / Vulkan graphics acceleration bridge

`runtime/metal_plugin/` contains an Objective-C Metal plugin (`MTLDevice` /
`MTLCommandQueue` / resources / encoders) backed by the Rust `accel` bridge.
It is syntax-checked by `make test-metal-plugin` (macOS SDK, no link, no GPU);
it is not linked into a loadable Metal plugin bundle by the host tests.

Implemented (software/translation path, hardware requires RADV + AMD GPU):

- `Navi3MetalDevice` creates a Vulkan context via `navi3_vk_device_create`
  (system Vulkan loader + RADV ICD enumerating an AMD `0x1002` adapter), owns
  the Vulkan device lifetime, and exposes buffer/texture/sampler/depth-stencil/
  library/render-pipeline/compute-pipeline creation.
- `Navi3MetalLibrary` compiles MSL source with the built-in Rust
  `runtime/src/shader/msl.rs` compiler (MSL subset -> SPIR-V 1.3), returns
  `Navi3MetalFunction` handles, and pipelines are built from compiled SPIR-V.
- Binary library loading (`navi3_library_load_binary`) supports UTF-8 MSL source,
  `N3MSL` source containers, `N3SPV1` SPIR-V containers, raw LLVM bitcode/wrapper
  AIR (disassembled via `llvm-dis` and compiled by the Navi3 AIR->SPIR-V translator
  when tools are available), and best-effort Apple `.metallib`/Mach-O embedded
  LLVM AIR bitcode extraction with clear diagnostics when no compilable AIR blob exists.
- `Navi3MetalCommandBuffer` records commands through the C ABI in
  `runtime/include/navi3_metal.h`. On commit, Rust translates the recorded
  stream into Vulkan command buffers (render passes/framebuffers, graphics and
  compute pipelines, descriptor sets, vertex/index bindings, draws,
  dispatches, buffer/image copies/fills, mip generation) and submits to the
  RADV graphics queue. Submission is serialized and waited on before return.
- Argument buffers are Tier 2 encoded/materialized: `Navi3MetalArgumentEncoder`
  writes deterministic 32-byte slots and Rust can decode/apply them via
  `navi3_cmd_bind_argument_buffer`.
- Indirect command buffers execute through real Vulkan indirect commands
  (`vkCmdDrawIndirect` / `vkCmdDrawIndexedIndirect` / `vkCmdDispatchIndirect`);
  GPU-indirect range buffers (`executeCommandsInBuffer:indirectBuffer:...`) are read
  for execution ranges and executed through the Vulkan indirect path.
- Residency/heaps: `Navi3MetalHeap` uses a real Rust/Vulkan heap (`VkDeviceMemory`
  allocation + linear suballocation tracking), and `Navi3MetalResidencySet` uses
  Rust residency FFI to pin/commit/request/end tracked allocations.
- Presentation/WSI: `Navi3MetalLayer` provides CAMetalDrawable/IOSurface-backed
  drawables, zero-copy IOSurface import via `VK_EXT_metal_objects` when available,
  CPU readback fallback, CALayer IOSurface presentation for WindowServer/CoreAnimation
  composition, and `Navi3StandalonePresenter` for standalone window/headless scanout.
- Ray tracing/mesh/tile: capability queries are explicit. RT build/refit/copy/compaction
  report explicit unsupported errors when `VK_KHR_acceleration_structure` is not enabled;
  mesh/tile pipeline creation returns clear unsupported errors.

Not implemented / limitations:

- No real hardware validation in this environment (no AMD RDNA 3 GPU, no RADV
  ICD/Vulkan loader runtime exercised here). `cargo test --features accel`
  covers host-side translation/validation/refusal paths only.
- Zero-copy IOSurface presentation depends on `VK_EXT_metal_objects` and a
  MoltenVK/driver stack that accepts IOSurface import for the selected format.
  When unavailable, the layer falls back to CPU readback (`getBytes`).
- The standalone WSI displays IOSurface contents via CALayer/AppKit or a headless
  scanout sink; it is not a WindowServer-private CAMetalLayer replacement and does
  not program DCN scanout registers directly.
- MSL compiler supports a broader practical subset but still not full Metal shading
  language (no templates/full stdlib).
- Apple metallib binaries are only loadable when they contain embedded LLVM AIR
  bitcode compilable by the Navi3 translator; proprietary archives without extractable
  AIR bitcode are rejected with diagnostics.
- Argument buffers are Tier 2 encoded/materialized in the bridge; full GPU descriptor
  indexing/Metal argument-buffer ABI parity is not implemented.
- Indirect command execution uses real Vulkan indirect draw/dispatch commands; Metal
  ICB encoding remains CPU-side and some advanced ICB features are unsupported.
- Ray tracing/mesh/tile require Vulkan extensions/features not enabled by this backend;
  unsupported RT operations return explicit errors and mesh/tile pipelines are reported unsupported.
- No code in this repository instantiates `Navi3MetalDevice` from the dext
  IOKit path; the plugin is not packaged/loaded by the Xcode project.

## Queue bring-up status

`rdna3_gfx_*` validates GC 11, stages RLC/PFP/ME/MEC microcode, allocates GFX ring storage, programs the CP ring, and polls `CP_RB_ACTIVE` with a finite timeout before reporting success. The register programming follows the Linux amdgpu `gfx_v11_0` direct-load/resume sequence (GC 11.0 base indices/offsets): RLC is loaded through `RLC_GPM_UCODE_ADDR/DATA` (v2 header, `ucode_size_bytes` dwords), PFP/ME/MEC are loaded as RS64 (v2.0) images (see below), with `CP_ME_CNTL`/`CP_MEC_CNTL` halted during load and unhalted by `rdna3_gfx_start()`. The CP doorbell range/control, `GRBM_GFX_CNTL` pipe select, and `CP_RB0_CNTL` (`KMD_QUEUE`) are programmed before enable.

`rdna3_gfx_ring_emit()` is the PM4 emit backend for `rdna3_n48n_open()`: it copies dwords into the mapped ring, updates the writeback wptr, and rings the GFX doorbell. It refuses while the CP is not enabled. The driver wires this ring into `OpenNative()` and maps the ring/writeback pages through the GART before starting the CP.

This is still a bring-up path: register sequencing has not been validated on physical RDNA 3 hardware. The host tests only validate the register protocol and ring emit behavior against a mock HAL. 

**RLC.** A v2.x RLC image is handled like `gfx_v11_0_rlc_resume()` with direct load: halt the CP if it was running, stop the RLC, disable clock and power gating, upload RLCG, then the LX6 IRAM/DRAM (v2.2+, and release LX6 from reset) and RLCP/RLCV (v2.3, and enable their threads), tell the RLC not to wait for an SMU handshake (there is no GFXOFF support) and set `RLC_CNTL.RLC_ENABLE_F32`. `rdna3_gfx_stop()` clears that bit again. Success only means the register took the write: nothing checks that the microcode booted. The clear-state buffer (`RLC_CSIB_*`) is **not** set up, and v2.4+ extras (tap delays, second RLC) are not loaded. Load RLC first, then PFP, ME and MEC; the driver starts the GFX ring after MEC.

**RS64 firmware.** PFP/ME/MEC images with a `gfx_firmware_header_v2_0` header (current linux-firmware) follow `gfx_v11_0_cp_gfx_load_{pfp,me}_microcode_rs64()` and `gfx_v11_0_cp_compute_load_microcode_rs64()`. Code and data are copied into one DMA buffer per engine, both 64 KB aligned in GPU address space and mapped through `rdna3_gfx_t::mapper` (the GART in the driver), so the GMC must be up (`RDNA3_E_NOTREADY` otherwise). The loader programs the instruction and data cache bases and the program counter, waits for the cache operations (50 ms timeout) and pulses the pipe reset. As in amdgpu, only graphics pipe 0 is programmed with RS64. MEC (4 pipes) is programmed and can be unhalted by `rdna3_gfx_mec_start()`, which now verifies RS64_CNTL status (halt/reset bits clear, pipe-active bits set) and reports errors. Compute queues are not created by GFX bring-up; they are created as MQD/ring/WB objects and mapped through MES `ADD_QUEUE`. Mock-tested only; no HW validation. Buffers live until reload or `rdna3_gfx_stop()`.

amdgpu normally loads GC 11 firmware through the PSP or RLC autoload rather than directly, so the direct path as a whole may behave differently on a real card.

Legacy v1 PFP/ME/MEC images are not supported: `rdna3_gfx_load_ucode()` answers `RDNA3_E_UNSUPP` before touching any register (the CP is not halted and the load stage does not advance). The old v1 path only wrote the jump table, without copying the image or programming the instruction cache base, so it could not run on hardware while still reporting success. GC 11 firmware in linux-firmware is RS64 only.

**MES.** Direct loading takes two `mes_firmware_header_v1_0` images, staged with
`rdna3_mes_load_fw()`: `gc_*_mes_2.bin` for the scheduler pipe (kind `mes`) and
`gc_*_mes1.bin` for the KIQ pipe (kind `mes_kiq`), in either order. Once both are
present the driver calls `rdna3_mes_start()`, which maps them into GART, programs
the `CP_MES_*` windows of each pipe, starts both pipes and runs
`rdna3_mes_hw_init()` (shared with the PSP path): KIQ HQD by registers, scheduler
queue via PM4 `MAP_QUEUES`, then `SET_HW_RESOURCES(_1)` and
`QUERY_SCHEDULER_STATUS`. Any failure halts MES and releases everything,
including the staged images. See [MES_BOOT.md](MES_BOOT.md).

Limitations: not validated on physical hardware (tests use a mock HAL); the RLC
must already be running; the log buffer and the scheduler MQD still pass DMA IOVAs.
`ADD_QUEUE` gets GART addresses for the MQD, wptr and per-process / per-queue
context pages, and the VM root as a physical address with PTE flags.

The driver exposes `kRDNA3LoadGCFirmware` for user-space uploads of RLC/PFP/ME/MEC/MES blobs. Full real-hardware bring-up remains incomplete and gated by `RDNA3Bringup`; firmware blobs are bundled in `driver/kext/Resources/` (see Firmware catalog).

`GPUReset()` performs an engine reset of the GFX/CP block through `rdna3_gfx_soft_reset()` (`GRBM_SOFT_RESET`); it is not a full PSP/GMC reset. The CP microcode is lost and must be reloaded.

`GPURecovery()` performs a best-effort recovery: stops MES (clearing tracked queue state), stops GFX/SDMA, issues GFX soft reset, rebuilds GMC/rings/IH, then on the PSP-loaded path reloads/restarts MES (`mes_boot_psp` + `mes_hw_init`) and restarts GFX (`gfx_adopt_psp` + `gfx_start` + `gfx_mec_start`). If restart fails, recovery returns an error (no silent continue). Active MES queue records are dropped during stop/reset; clients must remap queues after recovery. Mock-tested core paths only; no HW validation.

**SDMA v6.0 (mock-HAL end-to-end path, no HW validation).** `rdna3_sdma_*` implements SDMA0/SDMA1 queue0 bring-up and submission path: GC 11/SDMA v6 discovery, ring+WB DMA allocation (ring + 4 KB WB), direct microcode load (`rdna3_sdma_load_ucode/_slot`, common SDMA FW image validation) and `rdna3_sdma_boot()` normal start-path (optional FW load + start + RB/F32/status checks). Register programming follows `sdma_v6_0_gfx_resume` (RB registers, RPTR/WPTR writeback addresses, doorbell enable/offset, UTCL1 defaults, F32 unhalt, RB/IB enable). Ring emit uses SDMA doorbell/wptr semantics (`wptr<<2` in WB shadow and doorbell; RPTR read as `*(u64*)wb >> 2`).

Packets/APIs: NOP, COPY_LINEAR, WRITE, CONST_FILL, FENCE/64-bit FENCE, INDIRECT (VMID), TRAP, POLL_REGMEM, COND_EXE, SRBM_WRITE, GCR_REQ, 8-DW padding. High-level operations: `rdna3_sdma_copy()` (chunked linear copy + 64-bit fence wait), `rdna3_sdma_fill()` (CONST_FILL + GCR_REQ + fence wait), `rdna3_sdma_vm_invalidate()` (GCR_REQ + fence wait) and VMID/PTB context (`rdna3_sdma_set_vmid`). IRQ/completion is handled by `rdna3_sdma_process_irq()` (status read + fence completion bookkeeping); timeouts/errors record diagnostics and `rdna3_sdma_recover()` performs soft reset + restart. Multi-queue support is provided as software-managed queues with context switching onto HW queue0 (`queue_init/start/submit/switch/stop/fini`), mock-HAL tested; no HW multi-queue validation claim.

N48N SDMA submission remains SDMA v6.0 INDIRECT (VMID in header, DWORD IB size, 32-byte aligned base) and 64-bit fences with 8-DW-aligned emission. KEXT/DEXT probe/init/map SDMA0 and register an SDMA emitter with N48N on `OpenNative()`; start uses `rdna3_sdma_boot()` and remains best-effort when firmware/HW is unavailable.

Not validated on hardware: real SDMA copies/fills/fences on Navi 48, real firmware bring-up/PSP interaction, real IRQ delivery, and real multi-queue scheduling are not HW-proven. Host tests (`tests/test_sdma.c`, `tests/test_n48n.c`) validate packet byte encoding, boot/start status checks, firmware-load error handling, copy/fill/fence/wait, invalid address rejection, VMID/PTB + GCR invalidation packet path, IRQ status/completion bookkeeping, timeout/reset/recovery, and multi-queue context switching on mock HAL.

Ring submission: `kRDNA3Submit` (19, `scalarInput = { ring, dma_slot, dword_count }`) enqueues `{dma_slot, dword_count}`, advances the write pointer and rings the doorbell. It needs `RDNA3Bringup` and returns `kIOReturnNotReady` until `kRDNA3BindRingVmid` has bound a VMID to the ring, `kIOReturnBadArgument` for an unknown or too small DMA slot, and `kIOReturnNoResources` when the ring is full. `kRDNA3GetRingHead` (20, `scalarInput = { ring }`, `scalarOutput = { wptr }`) returns the free-running write pointer. Rust: `Device::submit_pm4()` / `Device::ring_head()`.

Log: `log stream --predicate 'eventMessage CONTAINS "RDNA3"'`



