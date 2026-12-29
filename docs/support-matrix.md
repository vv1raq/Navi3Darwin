# Support Matrix

This document is the canonical snapshot of what Navi3Darwin supports. Update it in the same PR/commit as any behavior change.

**Status legend:** `supported` (implemented + host-tested), `bringup-gated` (implemented, requires `RDNA3Bringup`, not HW-validated), `partial` (incomplete), `planned`, `unsupported`.

## GPUs (PCI IDs)

| PCI ID | Family | Codename / example | Catalog | Status | Notes |
|---|---|---|---|---|---|
| `0x744C` | Navi 31 | RX 7900 XT/XTX class | `psp_13_0_0` / `smu_13_0_0` / `gc_11_0_0` / `sdma_6_0_0` / `vcn_4_0_0` | bringup-gated | No hardware validation. Trust `rdna3ctl ip`. |
| `0x747E` | Navi 32 | RX 7800 XT (main target) | `psp_13_0_10` / `smu_13_0_10` / `gc_11_0_3` / `sdma_6_0_3` / `vcn_4_0_0` | bringup-gated | No hardware validation. Primary dev target. |
| `0x7480` | Navi 33 | RX 7600/7700 class | `psp_13_0_7` / `smu_13_0_7` / `gc_11_0_2` / `sdma_6_0_2` / `vcn_4_0_4` | bringup-gated | No hardware validation. |
| `0x7483` | Navi 33 | RX 7600M/variant | same as `0x7480` | bringup-gated | No hardware validation. |
| other RDNA3 | - | - | none | unsupported | Add catalog entry + IP verification before use. |

## Feature matrix

| Area | Feature | Status | Gated by | HW validated | Notes |
|---|---|---:|---|---:|---|
| Core | PCI attach / BAR0 MMIO map / DMA alloc | supported | - | no | Host-tested via mock HAL. |
| Core | IP discovery (v1/v2, table v2-v4) | supported | - | no | Read-only VRAM scan via MM_INDEX/DATA. |
| Core | Read-only default (no HW writes) | supported | `RDNA3Bringup=false` | no | Default personality setting. |
| PSP | SOS parse/CRC/catalog | supported | - | no | v1/v2/v2.3 headers; CRC32. Bundled Navi31/32/33 blobs validated by `test_fw_resources` (all headers, offsets, filename/IP catalog). |
| PSP | SOS stage to VRAM + boot | bringup-gated | `RDNA3Bringup` | no | Needs safe VRAM offset; BAR0 window limit. |
| PSP | KM ring, SETUP_TMR, LOAD_IP_FW for RS64 PFP/ME/MEC (kext) | partial | `RDNA3Bringup`+`RDNA3PSPLoad` | no | Mock-tested; no IMU/RLC autoload, CP is not started this way. |
| PSP | Full load (SMU/SDMA/CP/MES/IMU/RLC/VCN) + RLC autoload; DMUB authentication | bringup-gated | `RDNA3Bringup`+`RDNA3PSPLoad` (+`RDNA3PSPLoadAll`) | no | Mock-tested; after autoload CP and the MES scheduler are started; no MES user queues, no VCN. |
| GFX | IMU load/start (direct), IMU_I/IMU_D via PSP | bringup-gated | `RDNA3Bringup` | no | Mock-tested; no RLC RAM programming or autoload. |
| SMU | v13 mailbox read-only probe | bringup-gated | `RDNA3Bringup` | no | No clock/power changes. |
| GMC/VM | Aperture probe, GART, VMID 1..7, TLB flush | bringup-gated | `RDNA3Bringup` | no | Mock-tested only. |
| GMC/VM | PRT/sparse mappings | partial | `RDNA3Bringup` | no | VM/N48N path; no HW validation. |
| GMC/VM | VRAM allocator / visible-VRAM alloc | partial | `RDNA3Bringup` | no | Bounds checked; no display HW wiring. |
| ReBAR | BAR0/ReBAR read/log | supported | - | no | |
| ReBAR | Resize | bringup-gated | `RDNA3Bringup`+`RDNA3RebarResize` | no | Disabled by default; platform must support. |
| Rings | GFX ring alloc/map/emit/doorbell | bringup-gated | `RDNA3Bringup` | no | CP must be started. |
| GFX | RLC/PFP/ME/MEC load, CP start, MEC pipe start/status check | bringup-gated | `RDNA3Bringup` | no | RS64 path; MEC start verifies RS64_CNTL active/halt/reset status. Mock-tested; not HW-validated. |
| GFX | Soft reset / recovery | bringup-gated | `RDNA3Bringup` | no | Engine reset only; microcode lost. KEXT `GPURecovery` stops engines, rebuilds rings/GART, reloads PSP firmware and restarts MES/GFX/MEC on PSP path (mock-tested). No HW validation. |
| SDMA | SDMA v6.0 queue0 path: FW load/boot (direct ucode) + start status checks, linear copy/fill/fence/wait, GCR VM invalidation packet + VMID/PTB context, IRQ status/completion handling, timeout/recovery, software multi-queue/context switching | partial | `RDNA3Bringup` | no | End-to-end on mock HAL only; no real HW validation. |
| IH | MSI/workloop, ring0+ring1 drain/overflow, handlers, storm throttle | bringup-gated | `RDNA3Bringup` | no | Mock-tested core/KEXT paths; real MSI delivery still unvalidated on HW. |
| IH | Retry CAM ack/replay/clear + dedupe (repeated fault protection) | partial | `RDNA3Bringup` | no | Software CAM model only (no HW CAM-index programming). Mock-tested. |
| IH | MMHUB+GFXHUB VM_L2 fault status read/W1C clear | partial | `RDNA3Bringup` | no | Both hubs read/cleared on fault paths; mock-tested. No HW validation. |
| IH | Doorbell RPTR (BAR2) with MMIO fallback + diagnostics | partial | `RDNA3Bringup` + `RDNA3IHUseDoorbell` | no | Stable BAR2 write when valid; MMIO RPTR always published as fallback. Mock-tested. |
| Recovery | Source-specific recovery (CP/GFX, SDMA instance, MES path) | bringup-gated | `RDNA3Bringup` | no | Resets only selected path and notifies clients; MES restart requires PSP-booted state. Mock-tested primitives/contract; no HW validation. |
| Events | EOP/fault/reset/recovery userspace contract + backpressure/rate limit | partial | n/a | no | Coalesced packed events, storm cooldown drops floody EOP/SDMA/MES notifications, counters exposed via IH stats. No HW validation. |
| MES | Pipe0/KIQ boot, command queues, SET_HW_RESOURCES, ADD/REMOVE/SUSPEND/RESUME, queue lifecycle/ownership | bringup-gated | `RDNA3Bringup` | no | Mock-tested only. MES queue VMIDs are TLB-invalidated in software (VMID 8..15); no HW validation. |
| MES | Compute queue MQD/ring/WB/doorbell + MES ADD_QUEUE map/unmap, compute submit/fence (MES/N48N path) | partial | `RDNA3Bringup` | no | Mock-tested core path (MQD init, GART map, ADD_QUEUE, doorbell ring, IB+fence completion, N48N COMPUTE emitter routing). No HW validation; no real HQD register programming beyond MES packet submission. |
| DCN | Probe/readback (pipes/OTG/HUBP/HPD) | supported | - | no | Read-only. |
| DCN | Scanout/page flip (lock+address+status) | bringup-gated | `RDNA3Bringup` | no | Linear safe path; tiled/DCC unknown-span. |
| DCN | Modeset state machine (validate/DML-like calc/watermarks/timing/HUBP/OTG/MPC/DPP/OPP/HUBBUB) | partial | `RDNA3_DCN_BRINGUP_MODESET`/`_DCCG` | no | Mock-tested software path; conservative DML/watermark formulas, rollback on failure. No HW validation. |
| DCN | DISPCLK/DPPCLK control via SMU interface | partial | `RDNA3_DCN_BRINGUP_DCCG` | no | Mock SMU clock interface for tests; no real SMU clock programming. |
| DCN | DP/HDMI cold bring-up, DMUB messaging, EDID/AUX/link-training | partial | `RDNA3_DCN_BRINGUP_*` | no | DP link-train/AUX/EDID/DMUB helpers with error handling; HDMI is mock/software bring-up path (no PHY HDMI programming). No HW validation. |
| DCN | Atomic page flip (vblank/tearing protection/timeout/recovery) | partial | `RDNA3Bringup` | no | Mock-tested state machine: rejects pending flip (tearing protection), timeout recovery restores last good surface. |
| DCN | Hotplug IRQ handling, multi-output, cursor, planes, formats/tiling/DCC, MST/quirks | partial | `RDNA3_DCN_BRINGUP_*` | no | Software IRQ ingest/polling, output state, cursor/plane state machine; cursor HW regs unverified (UNSUPP). MST/quirks limited to contract/state (no full MST). |
| N48N | Hello/Query/Regs/BO/VA/Ctx/Submit/Wait/ImportHost | supported (core) | - | no | Host/mock tested. |
| N48N | Scanout/WSI selectors (instance 1) | partial | - | no | Can be bound to real DCN state machine (acquire/register/present/status/release update DCN SM). Mock-tested. No HW validation. |
| N48N | ScanoutX (instance 2) selectors | partial | `RDNA3_N48N_CAP_SCANX` | no | Software state + optional DCN state-machine binding; no HW validation. |
| N48N | DAL/mode/metal-nub | unsupported | - | - | Returns unsupported/denied in portable core. |
| Runtime | PM4 builder/proto/ABI layouts | supported | - | n/a | Unit tested. |
| Runtime | MSL/AIR->SPIR-V translation (`accel`) | partial | feature `accel` | no | Subset compiler; spirv-val required. |
| Runtime | Vulkan/RADV bridge (`accel`) | partial | feature `accel` | no | No AMD HW exercised. |
| Metal plugin | ObjC plugin / CAMetalLayer/IOSurface path | partial | macOS SDK | no | Syntax-checked; not HW-validated. |
| Security | User client cannot write regs | supported | - | n/a | WriteReg removed. |
| Security | FW parse CRC/size/bounds checks | supported | - | n/a | Negative tests present; SMU v2.1, SDMA v2.0, MES v1.0 and DMCUB/DMUB v1.x validators added; all 34 bundled blobs pass `test_fw_resources`. |

## Known limitations (release blockers)

- No validation on real RDNA 3 hardware (all core paths mock-tested only).
- User clients have no privilege check (`clientHasPrivilege`); add before wider testing.
- No signed/notarized distributable; KEXT loading requires local signing/policy.
- No graphics/display output guarantee; DCN cold bring-up/modeset/page-flip paths are mock-tested software state machines only (no real DISPCLK/SMU programming, no HDMI PHY programming, no HW-validated DML/DMUB/PHY).
- N48N scanout/scanx can drive DCN software state machine in mock tests; no real Metal present / HW scanout validation.
- Mesa/RADV not built/run on macOS against this KEXT.
- No stability guarantee; may hang/panic.

## Update policy

- Change this file whenever a feature moves between states.
- Every row that becomes `supported` on hardware must include: date, card PCI ID, macOS version, log reference.
- Do not mark HW-validated without a linked log/artifact from `docs/hw-validation-matrix.md`.