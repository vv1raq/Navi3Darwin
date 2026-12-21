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
  BAR0-visible window, the resulting MC address must be 1 MB aligned, offsets
  below 1 MiB are rejected, and the complete payload is checked against every
  active VBIOS/GOP scanout surface discovered by DCN readback immediately before
  the copy. If DCN readback fails, VRAM firmware staging fails closed.
- DCN scanout accepts a complete surface footprint inside either the discovered
  VRAM aperture or the GMC GART aperture. For GART targets, the dext additionally
  verifies every page in the surface footprint is currently mapped before writing
  the HUBP address registers.
- The N48N VRAM allocator (driver/gmc/rdna3_vram.c) enforces page-aligned
  size/alignment checks, rejects out-of-range/OOM allocations, and reserves known
  VRAM regions (low 1 MiB VBIOS/firmware guard, GMC scratch page, active DCN
  scanout reserved ranges, and configured reservations) to prevent overlap with
  those areas. VRAM BO CPU pointers are exposed only for ranges fully inside the
  visible BAR0 aperture when a BAR0 CPU mapping is present; GTT BOs keep the
  existing DMA mapping path.
- The shader translator rejects unsupported AIR/LLVM metadata, instructions,
  types, globals, initializers and CFG shapes instead of skipping them, and
  `shader::compile` validates the emitted SPIR-V with `spirv-val`. `llvm-dis`
  and `spirv-val` are external host tools run on uniquely named temporary
  files; validation is core SPIR-V 1.3 only (no Vulkan/GPU check). The
  translator is not a full Metal AIR frontend and is not connected to the Metal
  plugin.

## Known gaps (unverified on hardware)

- `FreeDMA` refuses pinned slots. Internal MES/GFX/RS64/IH/ring allocations are pinned while owned. Command-buffer DMA slots submitted via `rdna3_ring_submit` are tracked as in-flight per ring and are retired (unrefed/unpinned) only after confirmed completion of that submission, i.e. when the ring consumer advances `rptr` past it (`rdna3_ring_dequeue` / `rdna3_ring_advance`; `rdna3_ring_retire` is idempotent). `FreeDMA` therefore rejects still in-flight submit slots but succeeds once retired; ring teardown remains a final safety net for any unretired refs. `AllocDMA` is capped at 1 GiB aggregate per device (the DMA table is shared by all user clients).
- `kRDNA3MesMapQueue` validates MQD, write-pointer and page-table ranges against
  allocated, non-internal DMA slots, rejects overlap, and pins the backing slots
  until the MES queue is successfully removed or MES is stopped. This is slot
  ownership within this device client, not process-isolated DMA ownership.
- `kRDNA3Submit` and the N48N client let user space run PM4 on the GPU; the
  packets are not inspected.
- The DriverKit C++ shim compiles with the included Xcode project on macOS but
  has not been run on hardware; the Rust macOS client is not compiled here. Their
  input handling should still be audited.
- The Metal plugin is a real Vulkan-backed command recording/submission bridge
  (not a full Metal driver) and has not been hardware-validated in this
  environment. See `runtime/metal_plugin/README.md` for supported/unsupported
  paths and explicit limitations.
- The AIR -> SPIR-V translator only handles a strict textual LLVM IR subset with
  one AIR stage metadata line. Real Metal AIR metadata, stage I/O and MSL
  builtins are unsupported; emitted SPIR-V has not been loaded by a Vulkan
  driver or run on hardware.
- The fixed 1 MiB VRAM prefix guard and DCN scanout readback policy still need validation on physical cards; see [docs/DRIVER.md](DRIVER.md#where-the-sos-has-to-live).
- Mesa patch 0010 still has no verified canned Navi32 (gfx1101) device record. A Navi31 clone is deliberately not substituted: GB_ADDR_CONFIG and the canned MMR/tiling table need a real Navi32 capture.
- Firmware blobs must not be committed; only names/versions are listed in the
  catalog.

## Reporting

Open a GitHub issue with the card model/PCI ID, macOS version, and
`rdna3ctl` output. Do not post firmware blobs or credentials.

