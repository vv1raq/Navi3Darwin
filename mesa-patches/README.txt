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
- Kernel half (ours): driver/native/rdna3_n48n.c implements the N48N core selectors:
  Hello (0), QueryInfo (1), ReadRegs (2, RREG32 read-only MMIO window), BoCreate (3), BoFree (4),
  GemVa (5, map/unmap, incl. PRT/sparse), Ctx (6), Submit (7), WaitSeq (8), scanout/WSI (9..14:
  Query/Acquire/Register/Present/Status/Release, software-tracked state machine), host-memory
  import (21, BoImportHost), and scanout instance 2 / ScanoutX (22..26, software-tracked, gated by
  RDNA3_N48N_CAP_SCANX and requiring instance 0 acquire). Hello/QueryInfo report ABI major 1, minor 11.
  DAL/mode-trial/metal-nub selectors (15..20) are formally restricted in the portable core: shape-validated
  and return ABI-shaped DENIED/NOT_READY results (no DCN/SMU/DAL sequencing in portable core).
- Synchronization: optional internal lock (rdna3_n48n_set_lock) serializes call/close/set_queue;
  caller must serialize when no lock is provided. WaitSeq is poll/timeout based, reports busy/retired/emitted,
  and stops spinning when the session is marked lost (cancellation/abort path).
- Memory: VRAM BOs use the GMC VRAM allocator when available (physical VRAM domain) with BAR0
  CPU mapping when the platform exposes it; otherwise/system BOs use DMA (rdna3_table_alloc). QueryInfo
  reports VRAM/GTT heaps and caps plus ABI 1.10 budget words. GemVa supports PRT/sparse (PRT flag).
  Host-memory import (selector 21) pins caller pages and maps them per-page as SYSTEM memory
  (ownership/alignment/lifecycle validated, scattered page lists supported, per-client cap enforced).
  Scanout/WSI (selectors 9..14) and ScanoutX (22..26) are software-tracked state machines in the portable core;
  real DCN plane programming is platform-specific wiring.
  Submit routes by (ip_type, instance, ring): GFX/COMPUTE use GFX PM4 IB packets; SDMA uses SDMA IB
  packets when a matching queue emitter is registered; VCN queue IDs are validated/routed and use a
  portable generic IB wrapper (fence/seq semantics preserved via CPU-side fence fallback; real VCN packet
  format is platform/FW-specific). Legacy open registers GFX/0/0.
- Client model: portable core supports a role/capability gate (PRIV/APP). APP role is restricted to
  Hello/QueryInfo/BoCreate/BoFree/GemVa/Ctx/Submit/WaitSeq/BoImportHost; privileged selectors return
  NotPrivileged.
- GFX submission: the dext maps the GFX ring through the GART in bring-up mode
  (RDNA3Driver::InitRings) and OpenNative() wires rdna3_gfx_ring_emit() into
  rdna3_n48n_open(). It copies PM4 dwords into the ring, publishes the writeback wptr and rings
  the GFX doorbell. Submit is usable only after rdna3_gfx_start() succeeds (RLC/PFP/ME/MEC
  loaded and CP programmed); without a ring callback or while the CP is not enabled Submit
  answers NotReady, and with no ring room it answers NoResources.
- Firmware: current linux-firmware gc_11_0_0_pfp/me/mec.bin are RS64 (v2.0) images and go
  through the RS64 direct loader (docs/DRIVER.md, "Queue bring-up status"). The RLC is loaded and started
  too (without a clear-state buffer); the whole path is untested on hardware.
- Still missing / HW-dependent: real DCN/SMU/DAL sequencing for mode-trial/hold/release and DAL-step
  (portable core returns shaped DENIED/NOT_ARMED results), real Metal nub/accelerator publication binding,
  real VCN engine packet formats (portable core provides generic wrapper + fencing semantics), MES queue
  submission through N48N, physical VRAM CPU BAR0 mapping on real macOS hardware, per-session ownership
  enforcement across processes, and validating canned device info (gfx1100/gfx1102/gfx1201) against real
  Navi 31/33/48 cards. No real-GPU validation was performed in this environment.
- Tests: `make test-c` and `make test-rust` run on the host. The C suite includes
  tests/test_n48n.c (refusals and limits against a mock GPU) and tests/mesa_loopback.c, which
  links Mesa's own ac_darwin_kext.c from a patched Mesa tree
  (`make test-mesa MESA_DIR=/path/to/patched/mesa`) against rdna3_n48n.c on the mock. No macOS
  SDK or GPU is needed for these host tests.
Build Mesa/RADV on macOS (after applying patches)
-------------------------------------------------
  # deps: Python >= 3.10 with meson, ninja, mako, pyyaml and packaging, plus
  # glslangValidator >= 12.2 on PATH (Mesa requires it for the RADV BVH shaders).
  # pkg-config is not required for this configuration; expat and zlib come from
  # the macOS SDK. The pinned Mesa base needs no LLVM for the RADV-only build
  # (LLVM is optional/auto and may be absent).
  git clone https://github.com/notaz/mesa.git && cd mesa
  git checkout f5cb8ee032adabef599ae892ec4e42d796b84da9
  git am --keep-cr /path/to/Navi3Darwin/mesa-patches/0*.patch
  meson setup build-macos -Dplatforms=macos -Dvulkan-drivers=amd -Dgallium-drivers= \
      -Dbuildtype=release -Dprefix=$PWD/install-macos
  meson compile -C build-macos
  meson install -C build-macos

  # run (requires loaded RDNA3Driver kext/dext and RADV_DARWIN_CHIP set)
  export VK_ICD_FILENAMES=$PWD/install-macos/share/vulkan/icd.d/radeon_icd.*.json
  export RADV_DARWIN_CHIP=navi31   # or navi33 / gfx1201
  vulkaninfo --summary

- Build verified on macOS 15.8 x86_64 (Xcode clang 17, Python 3.12.16, meson 1.13.1,
  glslang 15.4.0): all 11 patches apply cleanly, libvulkan_radeon.dylib (Mach-O x86_64,
  vk_icd* entry points exported) and radeon_icd.x86_64.json install, and
  `make test-mesa MESA_DIR=<patched mesa>` passes.
- Loader verified without a GPU using Khronos Vulkan-Loader 1.4.372
  (`libvulkan.1.4.372.dylib`, x86_64) and `VK_ICD_FILENAMES=<...>/radeon_icd.x86_64.json`:
  the loader finds the manifest and loads `libvulkan_radeon.dylib` (confirmed by
  `VK_LOADER_DEBUG=all` and `DYLD_PRINT_LIBRARIES=1`), `vkCreateInstance` returns
  `VK_SUCCESS`, and `vkEnumeratePhysicalDevices` returns
  `VK_ERROR_INITIALIZATION_FAILED` with
  `radv-darwin: neither Navi48Bringup nor the RDNA3Driver extension is loaded
  (native backend unavailable)` / `radv/amdgpu: failed to initialize device`, as expected
  with no `RDNA3Driver` KEXT loaded. Nothing has been run on a GPU.
- NOT verified: nothing was run on a real GPU in this environment. The DriverKit client/dext glue
  still needs Xcode and the macOS SDK; register/firmware paths have only been exercised against mocks.
  Mesa build/run on macOS depends on local Mesa/macOS toolchain availability.
- An unsigned or unentitled Vulkan process may be refused by IOServiceOpen on a DriverKit
  extension; see Apple's com.apple.developer.driverkit.userclient-access entitlement.
