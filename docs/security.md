# Security notes

Scope: Navi3Darwin is an experimental, from-scratch driver for AMD RDNA 3 GPUs on
macOS. It is not a production driver and is intended for bring-up on a Hackintosh.
The rules below describe what the code is allowed to do and what is intentionally
not implemented.

## What the code does

- Enables bus mastering in PCI configuration space. The Resizable BAR code can
  also write config space, but the dext does not resize BARs.
- IP discovery writes `MM_INDEX`/`MM_DATA` to read VRAM, in every mode.
- With `RDNA3Bringup` set it programs hardware: PSP SOS boot, GMC, SMU queries,
  interrupts (IH), RLC/CP/MES firmware and rings, and the DCN scanout address.
- Firmware files are read by user space (`rdna3ctl`, Rust `Device`) into DMA
  slots; the dext does no disk I/O.
- Images are checked for structure and bounds before loading. A CRC is enforced
  only for the PSP SOS. GC and MES microcode is executed by the GPU as supplied;
  this driver does not authenticate it.

## What the code does not do

- The `WriteReg` selector was removed, so user clients cannot write arbitrary
  registers. They can still cause hardware writes through firmware loading,
  ring submission, MES queue map/remove and DCN scanout.
- The Metal plugin (`runtime/metal_plugin/`) allocates only host memory and does
  not submit GPU work. `navi3_submit()` accepts empty submissions and refuses
  non-empty ones; no `vkQueueSubmit`, PM4 or scanout path is connected.
- The shader translator (`runtime/src/shader/`, `accel` feature) only parses a
  strict LLVM IR subset and emits SPIR-V bytes; it does not load shaders into a
  driver, submit pipelines or execute code on the GPU.
- No PCI BAR resizing: `rdna3_rebar_resize()` exists but is not wired to
  `bar_reassign` (PCIDriverKit cannot move a BAR).

## Safety checks in place

- Device IDs are checked against the AMD vendor and an explicit Navi 31/32/33 ID
  allowlist; unknown IDs are rejected.
- All-ones register reads are treated as device-gone (`RDNA3_E_NODEV`).
- Polling loops have timeouts; a missing sign of life is an error, not a hang.
- VRAM staging bounds: the payload (rounded up to a dword) must fit in the
  BAR0-visible window, and the resulting MC address must be 1 MB aligned
  (required by the PSP protocol).
- The safe VRAM offset is a user-provided parameter; choosing one that overlaps
  the VBIOS framebuffer/display region is the caller's responsibility.
- The shader translator rejects unsupported AIR/LLVM metadata, instructions,
  types, globals, initializers and CFG shapes instead of skipping them, and
  `shader::compile` validates the emitted SPIR-V with `spirv-val`. `llvm-dis`
  and `spirv-val` are external host tools run on uniquely named temporary
  files; validation is core SPIR-V 1.3 only (no Vulkan/GPU check). The
  translator is not a full Metal AIR frontend and is not connected to the Metal
  plugin.

## Known gaps (unverified on hardware)

- `kRDNA3MesMapQueue` accepts MQD, write-pointer and page-table addresses from
  user space without checking that they belong to the caller.
- `kRDNA3Submit` and the N48N client let user space run PM4 on the GPU; the
  packets are not inspected.
- The DriverKit C++ shim and the Rust macOS client are not compiled here (no
  macOS SDK). Their input handling should be audited when Xcode is available.
- The Metal plugin bundle has not been compiled or run. It is a command-recording
  skeleton, not a Metal driver.
- The AIR -> SPIR-V translator only handles a strict textual LLVM IR subset with
  one AIR stage metadata line. Real Metal AIR metadata, stage I/O and MSL
  builtins are unsupported; emitted SPIR-V has not been loaded by a Vulkan
  driver or run on hardware.
- The safe VRAM offset depends on the card; see [docs/DRIVER.md](DRIVER.md#where-the-sos-has-to-live).
- Firmware blobs must not be committed; only names/versions are listed in the
  catalog.

## Reporting

Open a GitHub issue with the card model/PCI ID, macOS version, and
`rdna3ctl` output. Do not post firmware blobs or credentials.
