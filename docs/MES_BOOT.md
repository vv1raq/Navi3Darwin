# GC 11.0 MES bring-up (pipe 0 + optional KIQ pipe 1)

This revision implements GC 11.0 MES bring-up in the mock-hardware core:
pipe-0 scheduler boot, optional KIQ (pipe 1) boot with a separate ring/doorbell,
`SET_HW_RESOURCES`, `SET_SCHEDULING_CONFIG`, `SET_HW_RESOURCES_1`, and
`SET_LOG_BUFFER` submission paths.

## Implemented

- GC 11.0 MES discovery (`rdna3_mes_probe`): finds GC IP, requires major 11 and
  GC register base index 1.
- MES firmware staging (`rdna3_mes_load_fw`): parses `mes_firmware_header_v1_0`
  (v1.0), validates header/offset/size/version fields, copies instruction and
  data segments into separate pinned DMA buffers, records ucode/data IOVAs,
  sizes, start addresses and versions.
- MES scheduler ring setup (`rdna3_mes_init_ring`): allocates one pinned DMA
  buffer with layout `[ring][writeback page][scheduler context page]` (4 KiB WB
  + 4 KiB scheduler context), zeroes it, stores ring IOVA/size and
  scheduler-context IOVA.
- KIQ ring setup (`rdna3_mes_init_kiq_ring` / `rdna3_mes_set_kiq_doorbell`):
  optional pipe-1 ring with the same DMA layout and a separate doorbell.
- MES doorbell configuration (`rdna3_mes_set_doorbell`): stores BAR + byte
  offset (must be 8-byte aligned). The dext path uses BAR2
  `AMDGPU_NAVI10_DOORBELL_MES_RING0` (`RDNA3_MES_DOORBELL_OFFSET`); KIQ uses
  `RDNA3_MES_KIQ_DOORBELL_OFFSET`.
- Pipe boot (`rdna3_mes_start`): selects ME=3/pipe=0 via `GRBM_GFX_CNTL`,
  programs CP_MES instruction/data windows and program counter, invalidates/
  primes instruction cache, releases pipe 0, and requires `CP_MES_MINSTRET_LO`
  to advance before treating boot as successful. If a KIQ ring+doorbell is
  configured, pipe 1 is programmed with the same firmware image and released
  together with pipe 0.
- VMID/GART resource configuration (`rdna3_mes_configure_vmid_masks`): programs
  `vmid_mask_gfxhub/mmhub` and `paging_vmid` from GMC state (VMID0 + VMIDs 1..7
  when GMC is ready; zeroes when not ready). The configured values are used by
  `SET_HW_RESOURCES`.
- `SET_HW_RESOURCES` (`rdna3_mes_build_set_hw_resources` /
  `rdna3_mes_set_hw_resources`): MES v11 64-dword frame, opcode 0.
  Populated from verified driver data:
  - `vmid_mask_mmhub/gfxhub`, `gds_size`, `paging_vmid` from MES config state.
  - `g_sch_ctx_gpu_mc_ptr` = driver-owned scheduler-context DMA IOVA.
  - `query_status_fence_gpu_mc_ptr` = driver-owned ring WB ring-fence IOVA.
  - `gc_base/mmhub_base/osssys_base` = IP discovery bases (missing block => 0).
  - conservative flags: `disable_reset`, `use_different_vmid_compute`,
    `disable_mes_log` (cleared when log buffer is enabled),
    `enable_level_process_quantum_check`, `enable_reg_active_poll`.
  - `oversubscription_timer = 50`.
  - `event_intr_history_gpu_mc_ptr` points to the MES log buffer when allocated.
- `SET_SCHEDULING_CONFIG` (`rdna3_mes_build_set_scheduling_config` /
  `rdna3_mes_set_scheduling_config`): MES v11 opcode 1, 64-dword frame. Programs
  conservative default quanta/grace periods (`normal_yield_percent = 10`).
- Scheduler MQD (`rdna3_mes_init_scheduler_mqd`): allocates a driver-owned pinned
  DMA buffer (`RDNA3_MES_SCHQ_MQD_SIZE`) used as MES info/context storage for
  `SET_HW_RESOURCES_1`.
- `SET_HW_RESOURCES_1` (`rdna3_mes_build_set_hw_resources_1` /
  `rdna3_mes_set_hw_resources_1`): MES v11 opcode 19, 64-dword frame. Programs
  `mes_info_ctx_mc_addr/size` when a scheduler MQD is available.
- MES logging buffer (`rdna3_mes_init_log_buffer` / `rdna3_mes_build_set_log_buffer` /
  `rdna3_mes_set_log_buffer` / `rdna3_mes_read_log`): allocates a driver-owned
  pinned DMA log buffer, submits `SET_LOG_BUFFER` (opcode 9), and provides CPU
  readback of the buffer contents.
- ADD_QUEUE/REMOVE_QUEUE: MES v11 64-dword ABI. Queue parameters are validated
  against driver-owned DMA slots and doorbell BAR bounds before submission.
  ADD_QUEUE requires a registered GMC GPUVM context (VMID 1..7, in-use) and
  binds the queue to that VMID's root page table (`page_table_iova` must match
  the registered root). Queue records store MQD/wptr IOVAs for management.
- Per-process queue management helpers: `rdna3_mes_queue_count()` and
  `rdna3_mes_remove_queues_for_vmid()` (removes all mapped queues for a VMID).
- Stop (`rdna3_mes_stop`/`rdna3_mes_hw_stop`): disables MES engine (both pipes)
  before freeing/unpinning DMA buffers, including KIQ ring, scheduler MQD and
  log buffer.

## Limitations

- Bring-up mode only; no physical-GPU validation in this repository (tests use a
  mock register/DMA HAL).
- KIQ pipe 1 is booted with a separate ring/doorbell when configured; there is
  no separate KIQ submission API yet (scheduler ring is used for scheduler API
  packets).
- `SET_HW_RESOURCES_1` is submitted when requested by caller/kext; no firmware
  version gate beyond normal submit/timeout behavior.
- Logging is a buffer alloc/map/program/readback path; no interrupt-driven log
  parsing.
- No per-process userspace-facing queue lifecycle beyond core/kext helpers; N48N
  does not expose MES queue mapping directly.
- DMA IOVAs must be GPU-visible on the target platform; GC/MMHUB/OSSSYS base
  availability depends on IP discovery on the target ASIC.
