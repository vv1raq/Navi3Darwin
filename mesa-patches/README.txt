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
- All ten apply cleanly. On Linux the Darwin layer's host tests pass (acd_kext_test, 134 checks;
  acd_budget_test, 14 checks; see the comment at the top of each for the build line).
- 0010: RADV_DARWIN_CHIP = navi31 (gfx1100, default) | navi33 (gfx1102) | gfx1201.
  Navi32 (gfx1101) has no canned entry in Mesa. For RDNA 3 the expected GB_ADDR_CONFIG is not
  known, so it is logged and only enforced with RADV_DARWIN_GB_ADDR_CONFIG=0x....
- NOT done / NOT verified: nothing was built for macOS and nothing ran on a GPU. The meson build of
  the whole driver was not attempted. The kernel half is missing: this repository's dext does not
  implement the 27 N48N selectors (BoCreate/GemVa/Ctx/Submit/WaitSeq/QueryInfo/BoImportHost...),
  so the backend cannot talk to it yet. Either the dext grows an equivalent ABI (the clean seam is
  driver/dext + common/RDNA3Shared.h) or the Mesa-side marshaller (ac_darwin_kext.c) is rewritten
  for the RDNA3 selectors. The canned gfx1100 device info also still has to be checked against a
  real Navi 31 / 33.
