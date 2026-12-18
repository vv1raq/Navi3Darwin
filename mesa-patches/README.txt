RADV Darwin (macOS) patch series for Navi3Darwin
================================================

Patches 0001-0009 are taken unchanged from Cobalt64 (https://github.com/Almosst-DEV/Cobalt64,
mesa-patches/, MIT licence, (c) 2026 Navi48-MacOS contributors). They add a macOS backend to
Mesa's RADV: libdrm-amdgpu is emulated in userspace (src/amd/common/darwin/) on top of a kext
user client ("N48N" ABI, include/darwin/navi48_native_abi.h). 0010 (chip selection) and 0011
(IOKit lookup of the Navi3Darwin DriverKit extension) are ours.

Base: mesa f5cb8ee032adabef599ae892ec4e42d796b84da9 (VERSION 26.3.0-devel). That commit is
reachable from https://github.com/notaz/mesa ; gitlab.freedesktop.org/mesa/mesa is the upstream.

    git clone https://github.com/notaz/mesa.git && cd mesa
    git checkout f5cb8ee032adabef599ae892ec4e42d796b84da9
    git am --keep-cr /path/to/Navi3Darwin/mesa-patches/0*.patch

Status
------
- 0010 (ours): RADV_DARWIN_CHIP selects navi31 (gfx1100, default), navi33 (gfx1102) or gfx1201.
  Navi32 (gfx1101) has no verified canned device record in the pinned Mesa base. Do not synthesize one by copying Navi31: the canned MMR/tiling values need a real Navi32 capture. The live GB_ADDR_CONFIG is logged
  (from QueryInfo via 0007, with ReadRegs fallback). For RDNA 3 the expected value is not
  known, so it is enforced only when RADV_DARWIN_GB_ADDR_CONFIG=0x... is set; gfx1201 keeps
  the known constant. RADV_DARWIN_ALLOW_ADDRCFG=1 overrides a mismatch.
- 0011 (ours): the IOKit transport also looks up the RDNA3Driver DriverKit extension when the
  Navi48 kext class is not present.
- Kernel half (ours): driver/native/rdna3_n48n.c implements the N48N v1.0 core selectors:
  Hello (0), QueryInfo (1), ReadRegs (2, RREG32 read-only MMIO window), BoCreate (3), BoFree (4),
  GemVa (5, map/unmap), Ctx (6), Submit (7) and WaitSeq (8). Hello and QueryInfo report ABI major 1,
  minor 1. Minor 1 advertises ReadRegs + multi-queue submit + strict selector validation; it does
  NOT claim scanout/DAL/metal/host-import support. Selectors 9..26 (scanout, DAL/mode trial, Metal
  nub, host-memory import, instance-2 scanout) answer Unsupported (shape-validated) before touching
  hardware.
- Memory: every BO is a system-memory DMA allocation (rdna3_table_alloc), including BOs
  requested in the VRAM domain; there is no physical VRAM allocator and no BAR0 CPU mapping of
  BOs. QueryInfo reports 384 MiB for each heap (combined allocation cap 768 MiB) and a 256 MiB
  per-BO cap. GemVa rejects PRT/sparse mappings (Unsupported). No host-memory import, no scanout/WSI.
  Submit routes by (ip_type, instance, ring): GFX/COMPUTE use GFX PM4 IB packets; SDMA uses SDMA IB
  packets when a matching queue emitter is registered; VCN queue IDs are validated/routed but packet
  wrapping is not implemented in this portable core (Unsupported). Legacy open registers GFX/0/0.
- GFX submission: the dext maps the GFX ring through the GART in bring-up mode
  (RDNA3Driver::InitRings) and OpenNative() wires rdna3_gfx_ring_emit() into
  rdna3_n48n_open(). It copies PM4 dwords into the ring, publishes the writeback wptr and rings
  the GFX doorbell. Submit is usable only after rdna3_gfx_start() succeeds (RLC/PFP/ME/MEC
  loaded and CP programmed); without a ring callback or while the CP is not enabled Submit
  answers NotReady, and with no ring room it answers NoResources.
- Firmware: current linux-firmware gc_11_0_0_pfp/me/mec.bin are RS64 (v2.0) images and go
  through the RS64 direct loader (docs/DRIVER.md, "Queue bring-up status"). The RLC is loaded and started
  too (without a clear-state buffer); the whole path is untested on hardware.
- Still missing (needs macOS/hardware work): physical VRAM allocation with CPU BAR0 mapping,
  selector 2 ReadRegs (if user space ever needs it), host-memory import, sparse/PRT,
  scanout/WSI, compute/SDMA queues, MES queue submission through N48N, and validating the
  canned device info (gfx1100/gfx1102/gfx1201) against real Navi 31/33/48 cards.
- Tests: `make test-c` and `make test-rust` run on the host. The C suite includes
  tests/test_n48n.c (refusals and limits against a mock GPU) and tests/mesa_loopback.c, which
  links Mesa's own ac_darwin_kext.c from a patched Mesa tree
  (`make test-mesa MESA_DIR=/path/to/patched/mesa`) against rdna3_n48n.c on the mock. No macOS
  SDK or GPU is needed for these host tests.
- NOT verified: nothing was built on macOS (neither the dext nor RADV/Mesa) and nothing ran on
  a GPU. The DriverKit client/dext glue still needs Xcode and the macOS SDK; the register and
  firmware paths have only been exercised against mocks.
- An unsigned or unentitled Vulkan process may be refused by IOServiceOpen on a DriverKit
  extension; see Apple's com.apple.developer.driverkit.userclient-access entitlement.
