# GC 11.0 MES pipe-0 boot

This revision adds a GC 11.0 MES backdoor firmware boot path:
- discovers GC register aperture base index 1;
- selects ME=3 / scheduler pipe=0 through GRBM_GFX_CNTL;
- programs CP_MES instruction and data cache windows;
- invalidates/primes instruction cache;
- programs the MES program counter and releases pipe 0;
- treats MINSTRET_LO advancement as the minimum positive boot signal;
- stops the engine before freeing firmware/ring DMA buffers.

The dext `kRDNA3LoadGCFirmware` MES path wires load -> ring init -> MES doorbell
setup (BAR2, `AMDGPU_NAVI10_DOORBELL_MES_RING0`) -> `rdna3_mes_start()`, so the
staged firmware is now booted through the backdoor sequence above when bring-up
mode is enabled.
The sequence follows the upstream Linux AMDGPU `mes_v11_0.c` backdoor
loader and enable path. This is still not a claim of physical-GPU validation:
the boot path has only been exercised against a mock register file.
DMA IOVAs must be GPU-visible on the target DriverKit platform, and the
register aperture / GRBM selection must be confirmed on each supported ASIC.
The driver currently starts scheduler pipe 0 only; KIQ pipe 1 is intentionally
held reset. Full SET_HW_RESOURCES, scheduler MQD initialization, and
user-process VMID/GART queue mapping remain separate follow-up work.
