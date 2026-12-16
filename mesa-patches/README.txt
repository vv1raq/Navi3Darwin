RADV Darwin (macOS) patch series for Navi3Darwin
================================================

Patches 0001-0009 are taken unchanged from Cobalt64 (https://github.com/Almosst-DEV/Cobalt64,
mesa-patches/, MIT licence, (c) 2026 Navi48-MacOS contributors). They add a macOS backend to
Mesa's RADV: libdrm-amdgpu is emulated in userspace (src/amd/common/darwin/) on top of a kext
user client ("N48N" ABI, include/darwin/navi48_native_abi.h). 0010 is ours: chip selection.

Base: mesa f5cb8ee032adabef599ae892ec4e42d796b84da9 (VERSION 26.3.0-devel). That commit is
reachable from https://github.com/notaz/mesa ; gitlab.freedesktop.org/mesa/mesa is the upstream.

    git clone https://github.com/notaz/mesa.git && cd mesa
    git checkout f5cb8ee032adabef599ae892ec4e42d796b84da9
    git am --keep-cr /path/to/Navi3Darwin/mesa-patches/0*.patch

Status
------
- 0010: RADV_DARWIN_CHIP = navi31 (gfx1100, default) | navi33 (gfx1102) | gfx1201.
  Navi32 (gfx1101) has no canned entry in Mesa. The expected GB_ADDR_CONFIG for RDNA 3 is not
  known, so it is logged and only enforced with RADV_DARWIN_GB_ADDR_CONFIG=0x....
- 0011 (ours): the IOKit transport also finds the RDNA3Driver extension.
- Kernel half: driver/native/rdna3_n48n.c implements Hello, QueryInfo, BoCreate, BoFree, GemVa,
  Ctx, Submit and WaitSeq (ABI 1.8). `make test-mesa MESA_DIR=/path/to/patched/mesa` runs Mesa's
  own marshaller (ac_darwin_kext.c) against it on a mock GPU.
- Limits: all BOs are in system memory (no VRAM allocator), 384 MiB per heap, 256 MiB per BO;
  no host-memory import, sparse/PRT, scanout/WSI or compute queue.
- NOT working yet: the dext has no GFX command processor ring, so Submit returns NotReady and
  nothing can render. Still to do: load CP firmware, bring up the gfx ring (or a queue through
  MES), and give rdna3_n48n_open() an emit() callback for it.
- NOT verified: nothing was built on macOS (neither RADV nor the dext) and nothing ran on a GPU.
  The canned gfx1100 device info has to be checked against a real Navi 31 / 33.
- An unsigned or unentitled Vulkan process may be refused by IOServiceOpen on a DriverKit
  extension; see Apple's com.apple.developer.driverkit.userclient-access entitlement.
