# HW Validation Matrix & Test Plans

This document defines the minimum hardware bring-up validation for Navi 31/32/33 and the evidence required to mark a feature hardware-validated. All items are **manual on real hardware** unless marked automated.

## Target hardware

| Family | Representative PCI IDs | Reference card | Priority |
|---|---|---|---|
| Navi 31 | `0x744C` | RX 7900 XTX/XT | P2 |
| Navi 32 | `0x747E` | RX 7800 XT (main) | P0 |
| Navi 33 | `0x7480`, `0x7483` | RX 7600/7700 | P1 |

## Preconditions (all tests)

- macOS version recorded; SIP/kext policy documented.
- Host pre-flight passed: `make test-c` (including `test_fw_resources` over every bundled `.bin`) and `make check-kext` for the target device.
- KEXT built from recorded commit (`git rev-parse HEAD`) and installed.
- `RDNA3Bringup=false` baseline captured first; verify the IP discovery table (`rdna3ctl ip`) matches the catalog firmware versions before enabling writes.
- Logs captured: `log show --last 10m --predicate 'eventMessage CONTAINS "RDNA3"' > rdna3.log` (or `tools/collect-bringup.sh --stage stageA`).
- `rdna3ctl info/ip/gmc/smu` outputs attached.
- No other GPU driver claims the device (check ioreg).
- Step-by-step RX 7800 XT procedure and flags: [BRINGUP_RX7800XT.md](BRINGUP_RX7800XT.md).

## Host-side pre-flight (automated)

| ID | Area | Coverage | Automated |
|---|---|---|---|
| HOST-FW-001 | Firmware bundle validation | `tests/test_fw_resources.c`: all 34 `.bin` blobs in `driver/kext/Resources` parsed by header kind; filename vs header IP; Navi31/32/33 catalog completeness (SOS/SMU/SDMA/RLC/PFP/ME/MEC/MES/MES_KIQ/IMU/VCN); both DCN 3.2 DMUB files | yes (`make test-c`) |
| HOST-PKG-001 | KEXT bundle completeness | `tools/check-kext-bundle.sh`: plist keys/flags, Mach-O executable, kernel-only layout, all required `0x747E` resources, no runtime/tests/Metal plugin, header re-validation | yes (`make check-kext` / packaging) |

## Matrix

| ID | Area | Navi31 | Navi32 | Navi33 | Bringup | Automated | Evidence required |
|---|---|:---:|:---:|:---:|:---:|:---:|---|
| HW-PSP-001 | PSP probe (SOS alive / already running) | TODO | TODO | TODO | yes | no | log shows SOS status/version; `rdna3ctl psp` |
| HW-PSP-002 | SOS load via VRAM path | TODO | TODO | TODO | yes | no | `rdna3ctl fw <sos> <offset>` exit 0; PSP info flags |
| HW-PSP-003 | PSP bad-image refusal (negative) | TODO | TODO | TODO | yes | host-mock | error log; no HW state change |
| HW-GMC-001 | Aperture probe (fb_start/visible) | TODO | TODO | TODO | yes | no | `rdna3ctl gmc` values vs BAR0/VRAM |
| HW-GMC-002 | GART/VMID map+TLB flush | TODO | TODO | TODO | yes | no | no fault on mapped access; log |
| HW-GMC-003 | VM fault handling / IH report | TODO | TODO | TODO | yes | no | fault logged with address/vmid/hub |
| HW-SMU-001 | SMU v13 version/if/features read | TODO | TODO | TODO | yes | no | `rdna3ctl smu` matches expected MP1 v13 |
| HW-SMU-002 | SMU timeout/reject resilience | TODO | TODO | TODO | yes | host-mock | driver stays alive; error surfaced |
| HW-RING-001 | GFX ring alloc/map/wptr/doorbell | TODO | TODO | TODO | yes | no | `rdna3ctl ring` wptr advances |
| HW-RING-002 | Ring full/backpressure | TODO | TODO | TODO | yes | host-mock | NoResources returned; no hang |
| HW-IH-001 | MSI/vector installed | TODO | TODO | TODO | yes | no | log shows IH enabled; interrupt source |
| HW-IH-002 | CP EOP interrupt | TODO | TODO | TODO | yes | no | eop counter increments; notify received |
| HW-IH-003 | IV ring overflow/storm throttle | TODO | TODO | TODO | yes | host-mock | overflow/storm counters; system stable |
| HW-DCN-001 | Pipe probe/readback (active fb) | TODO | TODO | TODO | no | no | `rdna3ctl dcn` matches visible mode |
| HW-DCN-002 | Scanout address update / page flip | TODO | TODO | TODO | yes | no | visual flip or flip_status pending clears |
| HW-DCN-003 | Vblank status/wait | TODO | TODO | TODO | yes | no | vblank counter advances; wait returns |
| HW-DCN-004 | Modeset linear buffer (bringup) | TODO | TODO | TODO | yes | no | mode applied; screenshot/photo |
| HW-DCN-005 | HPD/AUX/DPCD/EDID read | TODO | TODO | TODO | yes | no | EDID block matches monitor |
| HW-N48N-001 | Hello/QueryInfo ABI handshake | n/a | n/a | n/a | no | host-mock | loopback test passes |
| HW-N48N-002 | BO create/map/unmap/submit/wait | TODO | TODO | TODO | yes | host-mock | submit returns seq; wait completes |
| HW-N48N-003 | SDMA submit/fence | TODO | TODO | TODO | yes | host-mock | fence signaled; data moved |
| HW-N48N-004 | Present/scanout slot register+flip | TODO | TODO | TODO | yes | host-mock | present count increments; displayed |

Status values: `TODO`, `PASS`, `FAIL`, `SKIP`, `N/A`. Replace with `PASS(date,commit,os)` when validated.

Code status: driver/plugin paths referenced by these tests are implemented in-tree (PSP/SMU/GMC/ring/IH/DCN/N48N code paths, gated bring-up, Metal plugin SPI/properties). HW columns remain TODO until executed on real Navi 31/32/33 hardware with logs attached.

## Test plans

### HW-PSP (Navi 31/32/33)

1. Boot with `RDNA3Bringup=true`, no manual FW load. Capture `rdna3ctl psp/ip`.
2. If SOS not alive: stage SOS to safe VRAM offset inside BAR0 (`rdna3ctl fw <sos> <offset>`). Record offset/BAR0 size.
3. Confirm `PSP_FLAG_SOS_ALIVE` and version. Reboot and confirm idempotent probe.
4. Negative: feed truncated/corrupt SOS (host mock automated) - must reject with no register writes.

Pass: SOS alive, version sane, no panic/hang. Fail: timeout, bad MC addr, hang, panic.

### HW-GMC

1. With bringup, capture `rdna3ctl gmc`. Validate fb_start/end within VRAM, gart placed at top of 47-bit space.
2. Run N48N BO map/unmap smoke; confirm no VM fault.
3. Inject invalid VA (negative test) and confirm VM fault is logged/counted but system survives.

Pass: apertures consistent, map/unmap works, faults contained.

### HW-SMU

1. `rdna3ctl smu` after bringup. Confirm MP1 v13, driver-if version, SMU version non-zero.
2. Confirm test message OK and features flag meaning recorded.
3. Repeat 10x to catch mailbox race/hang.

Pass: stable readback, no hang.

### HW-Ring / GFX

1. Load GC firmware (RLC/PFP/ME/MEC) via `rdna3ctl` flow; confirm CP active.
2. Submit minimal NOP/WRITE_DATA fence packet; poll ring head/fence.
3. Submit invalid packet (bad opcode/size) via mock test; on HW only submit well-formed packets.
4. Recovery: trigger soft reset, reload firmware, resubmit.

Pass: fence signals, reset recovers.

### HW-IH

1. Confirm IH enabled in log/MSI source attached.
2. Trigger EOP (small submission) and observe `cp_eop` counter.
3. Force VM fault (bad VA) and observe `vm_faults` + decoded address.
4. Storm test (host-mock): ensure throttling counters increment.

Pass: interrupts delivered, counters sane, no storm lockup.

### HW-DCN

1. Read-only probe with `RDNA3Bringup=false`: record active pipe/mode/address.
2. Bringup scanout: flip to a known linear buffer; confirm flip pending clears.
3. Vblank wait returns within expected interval.
4. HPD/EDID read matches connected monitor.
5. Modeset only on non-critical display path; capture photo.

Pass: no black screen hang; readback consistent.

### HW-N48N submit/present

1. Open native client, Hello/QueryInfo.
2. Create VRAM BO, map, upload small IB, submit GFX, WaitSeq.
3. SDMA copy + fence.
4. Register scanout slot and present (software-tracked path; real DCN only when HW-DCN-002 passes).

Pass: waits complete, no leaks, counters stable.

## Reporting template

Attach to issue/PR:

```
Card: <model> PCIID <ven:dev> rev <rev>
macOS: <version/build>
Commit: <sha>
BAR0: <size> ReBAR: <on/off>
Bringup: <on/off>
Test IDs: <HW-...>
Result: PASS/FAIL
Logs: <attached rdna3.log, rdna3ctl output>
Notes: <offsets, anomalies>
```
