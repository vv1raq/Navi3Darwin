# Security notes

Scope: Navi3Darwin is an experimental, from-scratch driver for AMD RDNA 3 GPUs on
macOS. It is not a production driver and is intended for bring-up on a Hackintosh.
The rules below describe what the code is allowed to do and what is intentionally
not implemented.

## What the code does

- Reads PCI configuration space only through `IOPCIDevice` configuration reads.
  The driver never rewrites PCI config space.
- Register access goes through explicit bring-up paths:
  - PSP boot sequence (`psp_v13_0` protocol): bootloader status polling,
    `C2PMSG_36 = fw_mc_addr >> 20`, `C2PMSG_35 = PSP_BL__LOAD_SOSDRV`,
    20 ms delay, sign-of-life change poll.
  - GMC init: aperture/cache/context programming from the amdgpu register maps.
- DMA slots are allocated with `IODMACommand` and mapped by the user client.
  The host fills them with firmware blobs.
- Firmware images are validated before any load: size, header version, SOS
  descriptor presence, and standard CRC-32 over `[32, size_bytes)`.
  Nothing is executed or interpreted from the image.

## What the code does not do

- No disk I/O in the dext. Firmware files are read by the user-space runtime
  (`rdna3ctl`, Rust `Device`), never by the kernel driver.
- No user clients can write registers: the `WriteReg` selector was removed; the
  user-client selectors are read-only info getters, the firmware load selectors
  (which stage a validated blob) and ring control. `kRDNA3Submit` only enqueues
  `{DMA slot, dword count}` on a ring and rings its doorbell; it requires
  `RDNA3Bringup`, a ring with a bound VMID, and a DMA slot that is allocated and
  large enough for the stated dword count.
- No arbitrary memory mapping by user clients. DMA slots are allocated by the
  driver and must be mapped by the caller.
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
