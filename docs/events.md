# RDNA3 Userspace Event Contract

This document defines the KEXT -> userspace notification contract for IH-driven
events. It is a software contract; it does **not** claim hardware validation.

## Delivery mechanism

- IOKit `IOService` notifications (`IOServiceAddInterestNotification` /
  `messageClients`).
- Legacy message: `kRDNA3MessageEop` (`iokit_vendor_specific_msg(0x52444e33)`,
  `'RDN3'`). Argument is the cumulative CP EOP count (`uintptr_t`).
- Generic message: `kRDNA3MessageEvent` (`iokit_vendor_specific_msg(0x52444e34)`,
  `'RDN4'`). Argument is a packed `uintptr_t`:

```c
packed = type | (source << 8) | (counter << 16)
```

Helpers in `common/RDNA3Shared.h`: `rdna3_event_pack/type/source/counter`.

`RDNA3Shared.h` is the ABI source of truth for event IDs; Rust mirrors the
structs/IDs where used.

## Event types

| Type | Name | Source field | Counter/data |
|---|---|---|---|
| 1 | `RDNA3_EVT_EOP` | 0 | cumulative CP EOP count |
| 2 | `RDNA3_EVT_VM_FAULT` | hub (`0=GFXHUB`, `1=MMHUB`) | cumulative VM fault count |
| 3 | `RDNA3_EVT_CP_FAULT` | CP source id (`RDNA3_IH_SRC_CP_*`) | cumulative CP fault count |
| 4 | `RDNA3_EVT_SDMA_IRQ` | SDMA instance (0..3, `0xFF` unknown) | cumulative SDMA IRQ count |
| 5 | `RDNA3_EVT_MES_IRQ` | MES source id | cumulative MES IRQ count |
| 6 | `RDNA3_EVT_OVERFLOW` | 0 | cumulative IH overflow count |
| 7 | `RDNA3_EVT_STORM` | 0 | cumulative storm count |
| 8 | `RDNA3_EVT_RESET` | reason/status (0=ok path) | reset sequence/counter |
| 9 | `RDNA3_EVT_RECOVERY` | status (`0=ok`, non-zero=error/kind) | recovery sequence/counter or source id |

## Backpressure and rate limiting

IH processing is bounded (`RDNA3_IH_MAX_BATCH` entries per process call, bounded
drain loops per interrupt). This prevents an interrupt storm from creating an
unbounded handler loop.

Notifications are coalesced and rate-limited in the KEXT interrupt path:

- Coalescing: if the per-type counter did not change, the notification is dropped
  and `notifyDropped` is incremented.
- Storm cooldown: when a storm is detected, the driver enables a cooldown window.
  During cooldown, high-frequency events (`EOP`, `SDMA_IRQ`, `MES_IRQ`) are
  dropped (counter not advanced, so the next change after cooldown is delivered).
- Fault/overflow/reset/recovery/storm events are not suppressed by cooldown (they
  are still coalesced by counter) so diagnostics are not lost.
- Dropped notifications are exposed as `RDNA3IHStats.notifyDropped` (and mirrored
  from KEXT counters). Storm/overflow counters are also exposed.

Clients must treat notifications as wakeups/hints and poll `kRDNA3GetIHStats`
for authoritative counters.

## Fault handling contract

- VM faults (`GFXHUB`/`MMHUB`) snapshot and W1C-clear VM_L2 fault status for the
  reporting hub and also read/clear the peer hub.
- Retry faults (ring1/retry) are recorded in a software CAM entry as
  pending+acked, deduped by `(hub, vmid, pasid, addr, node_id)` to protect
  against repeated processing. Replay/clear is explicit software bookkeeping
  (`rdna3_ih_retry_cam_replay_*` / `clear_*`); no hardware CAM programming is
  performed.
- Non-retry faults are counted and status is cleared; no CAM replay is implied.

## Recovery contract

`kRDNA3RecoverSource(kind, instance)`:

- `kind=1` (CP/GFX): targeted GFX/CP soft reset only.
- `kind=2` (SDMA): soft reset + restart of selected SDMA instance only.
- `kind=3` (MES): targeted MES stop/restart of MES scheduler path only; no
  GFX/SDMA/GMC reset. Requires PSP-booted state for restart.

Recovery/reset emits event notifications; clients should re-query status and, for
MES recovery, remap queues as needed.

## Compatibility

- Existing selector IDs and struct layouts remain unchanged.
- `kRDNA3MessageEop` remains emitted for compatibility (subject to storm
  rate-limiting/backpressure; use `kRDNA3MessageEvent` + polling for robust
  handling).
