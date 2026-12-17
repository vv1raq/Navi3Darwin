# GC 11.0 MES bring-up (pipe 0)

This revision implements a minimal GC 11.0 MES bring-up path beyond the pipe-0
backdoor boot: after MES pipe 0 is observed running, the driver submits
`MES_SCH_API_SET_HW_RESOURCES` (MES v11, opcode 0) on the MES scheduler ring and
waits for API + ring fences.

## Actually implemented

- GC 11.0 MES discovery (`rdna3_mes_probe`): finds GC IP, requires major 11 and
  GC register base index 1.
- MES firmware staging (`rdna3_mes_load_fw`): parses `mes_firmware_header_v1_0`
  (v1.0), validates header/offset/size/version fields, copies instruction and
  data segments into separate pinned DMA buffers, records ucode/data IOVAs,
  sizes, start addresses and versions.
- MES ring setup (`rdna3_mes_init_ring`): allocates one pinned DMA buffer with
  layout `[ring][writeback page][scheduler context page]` (4 KiB WB + 4 KiB
  scheduler context), zeroes it, stores ring IOVA/size and scheduler-context
  IOVA.
- MES doorbell configuration (`rdna3_mes_set_doorbell`): stores BAR + byte
  offset (must be 8-byte aligned); the dext path uses BAR2
  `AMDGPU_NAVI10_DOORBELL_MES_RING0` (`RDNA3_MES_DOORBELL_OFFSET`).
- Pipe-0 backdoor boot (`rdna3_mes_start`): selects ME=3/pipe=0 via
  `GRBM_GFX_CNTL`, programs CP_MES instruction/data windows and program counter,
  invalidates/primes instruction cache, releases pipe 0, and requires
  `CP_MES_MINSTRET_LO` to advance before treating boot as successful.
- `SET_HW_RESOURCES` packet build (`rdna3_mes_build_set_hw_resources`): MES v11
  64-dword frame, opcode `SET_HW_RESOURCES` (0), pack(4) layout. Populated only
  from verified driver data:
  - `g_sch_ctx_gpu_mc_ptr` = driver-owned scheduler-context DMA IOVA.
  - `query_status_fence_gpu_mc_ptr` = driver-owned ring WB ring-fence IOVA.
  - `gc_base/mmhub_base/osssys_base` = IP discovery bases (missing block => 0).
  - conservative bring-up flags: `disable_reset`,
    `use_different_vmid_compute`, `disable_mes_log`,
    `enable_level_process_quantum_check`, `enable_reg_active_poll`.
  - `oversubscription_timer = 50`.
  - VMID masks/GDS/paging/HQD masks/aggregated doorbells/log/event pointers are
    left zero (no user VMIDs, no reserved queues, no logging).
- `SET_HW_RESOURCES` submission (`rdna3_mes_set_hw_resources`, called by
  `rdna3_mes_start`): writes packet to ring, writes WB wptr, rings MES doorbell,
  then waits for API fence + QUERY_SCHEDULER_STATUS ring fence. On failure the
  engine is disabled and MES state is rolled back.
- ADD_QUEUE/REMOVE_QUEUE packet build/submit paths remain implemented with MES
  v11 64-dword ABI; queue parameters are validated against driver-owned DMA
  slots and doorbell BAR bounds before submission. ADD_QUEUE also requires a
  registered GMC GPUVM context (VMID 1..7, in-use) and binds the queue to that
  VMID's root page table (`page_table_iova` must match the registered root).
- Stop (`rdna3_mes_stop`/`rdna3_mes_hw_stop`): disables MES engine before
  freeing/unpinning DMA buffers.

## Explicitly not implemented / limitations

- Only MES scheduler pipe 0 is used. KIQ pipe 1 is intentionally held reset.
- Bring-up mode only; no physical-GPU validation in this repository (tests use a
  mock register/DMA HAL).
- No `SET_HW_RESOURCES_1`, no scheduler MQD initialization, no
  `SET_SCHEDULING_CONFIG`, no logging buffer setup.
- No per-process VMID/GART queue mapping beyond GMC VMID/root binding. ADD_QUEUE
  requires a registered GMC VMID (1..7) and its registered root page table; the
  VMID is encoded in the ADD_QUEUE packet as the queue GPUVM context (not a
  debug-only tag). SET_HW_RESOURCES VMID masks remain zero in bring-up.
- No userspace-supplied addresses/IDs are trusted for SET_HW_RESOURCES; packet
  pointers/bases come from driver DMA/IP discovery state.
- DMA IOVAs must be GPU-visible on the target platform; GC/MMHUB/OSSSYS base
  availability depends on IP discovery on the target ASIC.
