# GC 11.0 MES bring-up (scheduler pipe 0 + KIQ pipe 1)

This revision implements GC 11.0 MES bring-up in the mock-hardware core:
pipe-0 scheduler and pipe-1 KIQ boot,
`SET_HW_RESOURCES`, `SET_SCHEDULING_CONFIG`, `SET_HW_RESOURCES_1`, and
`SET_LOG_BUFFER` submission paths.

## Implemented

- GC 11.0 MES discovery (`rdna3_mes_probe`): finds GC IP, requires major 11 and
  GC register base index 1.
- MES firmware staging (`rdna3_mes_load_fw`): parses `mes_firmware_header_v1_0`
  (v1.0), validates header/offset/size/version fields, copies instruction and
  data segments into separate pinned DMA buffers, records ucode/data IOVAs,
  sizes, start addresses and versions.
- Direct load (`rdna3_mes_start`): needs both images, staged with
  `rdna3_mes_load_fw` (pipe 0: `gc_*_mes_2.bin`, pipe 1: `gc_*_mes1.bin`;
  firmware kinds `mes` and `mes_kiq`, uploaded in either order). It maps all
  images into GART (data 64 KB aligned), programs the CP_MES windows per pipe,
  primes the instruction cache on the second load, starts both pipes and calls
  `rdna3_mes_hw_init`.
- Command queues, shared with the PSP path (`rdna3_mes_hw_init`): KIQ HQD by
  registers, scheduler queue through a PM4 `MAP_QUEUES` on the KIQ, then
  `SET_HW_RESOURCES(_1)` and `QUERY_SCHEDULER_STATUS` on the scheduler ring.
  The KIQ never receives MES API frames.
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
  before unmapping and freeing DMA buffers, including firmware, queues,
  scheduler MQD and log buffer.

## Limitations

- Bring-up mode only; no physical-GPU validation in this repository (tests use a
  mock register/DMA HAL).
- Direct load assumes the RLC is already running; this is not checked.
- `SET_LOG_BUFFER` and the optional scheduler MQD still pass DMA IOVAs rather
  than GART addresses.
- MES runs user queues under VMIDs it assigns from 8..15, while the driver
  invalidates TLBs for its own VMIDs 1..7. Unmapping memory from a VM with a
  live queue can leave stale translations.
- `SET_HW_RESOURCES_1` is submitted when requested by caller/kext; no firmware
  version gate beyond normal submit/timeout behavior.
- Logging is a buffer alloc/map/program/readback path; no interrupt-driven log
  parsing.
- No per-process userspace-facing queue lifecycle beyond core/kext helpers; N48N
  does not expose MES queue mapping directly.
- DMA IOVAs must be GPU-visible on the target platform; GC/MMHUB/OSSSYS base
  availability depends on IP discovery on the target ASIC.
