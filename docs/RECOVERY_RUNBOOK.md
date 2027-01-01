# RDNA3 bring-up diagnostics and recovery runbook

This runbook covers failure modes seen or expected during RDNA3 bring-up on macOS
(Navi 31/32/33, primary target RX 7800 XT `1002:747E`). It is **not** a claim of
hardware validation. Every command below is either read-only or explicitly marked as
bring-up/destructive.

Authoritative status: [support-matrix.md](support-matrix.md),
[hw-validation-matrix.md](hw-validation-matrix.md), [BRINGUP_RX7800XT.md](BRINGUP_RX7800XT.md),
[DRIVER.md](DRIVER.md).

## PCI-only first boot

If a test machine repeatedly restarts, revert to the known-working EFI or disable
the KEXT in OpenCore first. Record whether the machine boots with the driver
disabled. Keep a working recovery boot available and save any existing panic report.
Do not enable hardware bring-up to diagnose a boot loop.

For RX 7900 XT (Navi 31, PCI `1002:744c`), check the newly built bundle on the
build Mac and confirm the default personality before a controlled test.

```bash
KEXT=/path/to/RDNA3Driver.kext
./tools/check-kext-bundle.sh --device 0x744C --kext "$KEXT"
/usr/libexec/PlistBuddy -c 'Print :IOKitPersonalities:RDNA3Driver' "$KEXT/Contents/Info.plist"
```

Keep `RDNA3SafeProbe=true` and all other driver switches false. After a successful
test boot, capture the provider properties and the kernel log.

```bash
ioreg -r -c RDNA3Driver -l
log show --last boot --predicate 'eventMessage CONTAINS "RDNA3:"'
```

Expect `RDNA3Mode = PCI-only`, the device ID and BAR sizes. No accelerator or
user client should be available. If the machine still restarts, revert the EFI
and collect the panic backtrace or a photo of the last verbose messages, the
exact KEXT revision and plist, OS and OpenCore versions, other graphics KEXTs,
boot arguments and PCI/ReBAR settings. Redact serial numbers and identifiers.

The commands using `rdna3ctl` below require a later stage with Safe Probe
explicitly disabled. Discovery enables PCI memory access if needed and writes
the VRAM index registers. It can fail on a busy PCI provider. Hardware bring-up
additionally requires a complete matching firmware IP catalog. PM and accelerator
publication are separate experimental opt-ins. The same readiness checks run
after a deferred firmware upload. A completed CP fence is required before
publishing an accelerator. PM also requires PSP-loaded firmware and a valid SMU.

Leave `RDNA3EnableBACO` off during initial testing. With PM enabled, sleep
normally retains resources in GFXOFF. Cold restart is experimental and requires
an explicit BACO opt-in, no active display, no accelerator, no user client
exposure and a reloadable PSP firmware set. Wake rechecks the IP catalog, loads
firmware and verifies engine readiness. A failed transition blocks submissions
and records `RDNA3PowerError` in IORegistry. Collect logs and reboot with the
known-working EFI before trying another transition.

`RDNA3EnableVCN`, `RDNA3EnableRT`, `RDNA3EnableAzalia` and `RDNA3EnableACP`
are independent experimental switches, all off by default. They require a
successful IP probe. VCN also requires its firmware in the PSP load. Engine
initialization alone does not provide a native video or ray tracing queue.

## Golden rules

- **Default to read-only.** Keep `RDNA3Bringup=false` until Stage A evidence is captured.
- **One change at a time.** Change one flag/stage, reload, capture logs, then proceed.
- **Never mark HW-validated without artifacts.** A "worked once" note is not validation.
- **Do not load mismatched firmware.** If `rdna3ctl ip` does not match the bundled catalog
  for the card, stop before `RDNA3PSPLoad`/`RDNA3PSPLoadAll`/DMUB load.
- **Have recovery boot ready** before any stage that writes registers or loads firmware.

## Evidence to capture for every incident

Collect before rebooting when possible (`tools/collect-bringup.sh` automates this):

```bash
tools/collect-bringup.sh --stage incident --last 10m
# or manually:
mkdir -p ~/rdna3-bringup/incident
rdna3ctl dump ~/rdna3-bringup/incident/dump.txt
rdna3ctl info > ~/rdna3-bringup/incident/info.txt
rdna3ctl ip > ~/rdna3-bringup/incident/ip.txt
rdna3ctl psp > ~/rdna3-bringup/incident/psp.txt
rdna3ctl gmc > ~/rdna3-bringup/incident/gmc.txt
rdna3ctl smu > ~/rdna3-bringup/incident/smu.txt
rdna3ctl gfx-status > ~/rdna3-bringup/incident/gfx-status.txt
rdna3ctl sdma-status > ~/rdna3-bringup/incident/sdma-status.txt
rdna3ctl mes-status > ~/rdna3-bringup/incident/mes-status.txt
rdna3ctl rings > ~/rdna3-bringup/incident/rings.txt
rdna3ctl ih > ~/rdna3-bringup/incident/ih.txt
rdna3ctl dcn > ~/rdna3-bringup/incident/dcn.txt
log show --last 10m --style compact --predicate 'eventMessage CONTAINS "RDNA3"' \
  > ~/rdna3-bringup/incident/rdna3.log
ioreg -r -c RDNA3Driver -l > ~/rdna3-bringup/incident/ioreg.txt
sw_vers > ~/rdna3-bringup/incident/sw_vers.txt
git rev-parse HEAD > ~/rdna3-bringup/incident/commit.txt
```

Also record: PCI ID/rev, VBIOS version (if known), BAR0 size/ReBAR state, VRAM size,
selected SOS VRAM offset, enabled kext flags, whether boot display/SSH survived.

## Safe command matrix

| Command | Writes HW? | When safe |
|---|---:|---|
| `rdna3ctl info/ip/gmc/smu/dcn/gfx-status/mes-status/sdma-status/rings/ih/psp/dump` | no (read-only queries) | Any time driver is attached |
| `rdna3ctl fw <sos.bin> <offset>` | yes (DMA + VRAM + PSP boot) | Stage B only, after IP/offset checks |
| `rdna3ctl gfx-smoke --bringup <ms>` | yes (ring/CP submit) | Only after `FW: CP running` |
| `rdna3ctl sdma-smoke 0 --bringup <ms>` | yes (SDMA submit) | Only after `FW: SDMA0 running` |
| `rdna3ctl submit/compute --bringup` | yes | Only after confirmed ring/MES state |
| `rdna3ctl reset --bringup` | yes (engine reset) | Recovery only; expect microcode loss |
| `rdna3ctl fb-flip/fb-scanout/fb-modeset --bringup` | yes (DCN registers) | Only on non-critical display path |

Never run destructive commands in a script that keeps going after an error.

## Recovery boot / rollback

If the display is black but the machine is reachable (SSH):
- Capture logs remotely (`log show`, `rdna3ctl dump`, `kmutil showloaded`).
- Unload only if safe: `sudo kmutil unload --bundle-path /Library/Extensions/RDNA3Driver.kext`.
- Remove/disable flags and rebuild kernel collection.

If the system cannot boot or panics during kext load:
1. Boot to macOS Recovery.
2. Mount the system volume (Disk Utility / `diskutil mount`).
3. Remove the kext:
   ```bash
   rm -rf /Volumes/<SystemVolume>/Library/Extensions/RDNA3Driver.kext
   ```
   or reset flags to false in its `Info.plist`.
4. Rebuild kernel collection:
   ```bash
   kmutil install --volume-root /Volumes/<SystemVolume> --update-all
   ```
5. If third-party kexts block boot, use:
   ```bash
   kmutil trigger-panic-medic --volume-root /Volumes/<SystemVolume>
   ```
6. Reboot normally, then reinstall a read-only (`RDNA3Bringup=false`) build.

For a development machine, keep a known-good read-only KEXT and a second boot volume.

## Failure modes

### 1. PSP timeout / SOS not alive

**Symptoms**
- `RDNA3: PSP SOS is not running; upload card-specific PSP SOS blob ...`
- `rdna3ctl fw ...` returns timeout / `PSP VRAM firmware load failed ...`
- `C2PMSG_81` stays zero or `0xFFFFFFFF`; bootloader bit not set.

**Likely causes**
- Wrong SOS blob for the reported MP0 version.
- SOS staged at unsafe VRAM offset (overlaps active scanout or outside visible BAR0).
- BAR0/ReBAR too small for selected offset.
- PSP already in bad state from previous experiment; cold boot required.
- Card-specific PSP behavior differs from assumed Navi 32 flow.

**What to capture**
- `rdna3ctl ip`, `rdna3ctl psp`, `rdna3ctl dcn`, `rdna3ctl gmc`.
- Exact command used: blob path, offset, BAR0 size, VRAM size.
- `log show` lines around `PSP`, `C2PMSG`, `VRAM firmware load`.

**Safe recovery**
- Do not retry with different random offsets. Compute a 1 MiB-aligned offset inside
  visible BAR0 and outside active scanout/reserved regions.
- If PSP was partially poked, cold boot before next attempt.
- Roll back to `RDNA3PSPLoad=false`, `RDNA3PSPLoadAll=false`, `RDNA3DMUBLoad=false`.
- Keep `RDNA3Bringup=true` only if read-only probes are still needed; otherwise set false.

**Do not do**
- Do not enable `RDNA3PSPLoadAll` after a manual SOS timeout.
- Do not use an offset that overlaps `rdna3ctl dcn` scanout range.

### 2. CP start fail / no fence

**Symptoms**
- `FW: CP start failed: ...`
- `FW: CP started but wrote no fence: ...`
- `rdna3ctl gfx-status` shows CP not active / rings not usable.
- `rdna3ctl gfx-smoke --bringup` times out.

**Likely causes**
- PSP autoload incomplete (`LOAD_IP_FW`/RLC/autoload state wrong).
- PFP/ME/MEC microcode mismatch for GC version.
- GFX ring/wptr/doorbell not programmed consistently.
- MEC/HQD state not actually active after start.
- Previous failed attempt left CP/microcode in undefined state.

**What to capture**
- `rdna3ctl gfx-status`, `rdna3ctl rings`, `rdna3ctl psp`, `rdna3ctl ih`.
- `rdna3ctl ip` GC/MP0/MP1 rows.
- Log lines: `FW: CP ...`, `RLC`, `PFP/ME/MEC`, doorbell/ring setup.

**Safe recovery**
- Do not issue more submits after a no-fence condition.
- Run `rdna3ctl reset --bringup` only if the driver reports a recoverable engine state;
  otherwise cold boot.
- After reset, expect microcode loss: reload/restart path must be rerun.
- If repeated, disable bring-up writes and capture Stage A/B evidence.

### 3. SDMA no fence

**Symptoms**
- `FW: SDMA0 wrote no fence: ...`
- `rdna3ctl sdma-smoke 0 --bringup 2000` times out.
- `rdna3ctl sdma-status` shows ring active but no completion.

**Likely causes**
- SDMA microcode not loaded/booted for selected instance.
- Ring/doorbell/WPTR programming mismatch.
- VMID/PTB/GART context invalid for SDMA packet.
- Fence address not visible/coherent as expected.
- Wrong instance/queue selected.

**What to capture**
- `rdna3ctl sdma-status`, `rdna3ctl gmc`, `rdna3ctl rings`, `rdna3ctl ih`.
- SDMA instance, queue, timeout, and command used.
- Log lines: `SDMA`, `fence`, `reset`, `doorbell`.

**Safe recovery**
- Stop further SDMA submits.
- Prefer per-instance reset/recovery path over full system reboot when available and
  the log says recovery completed.
- If reset fails or GPU is wedged, cold boot.
- Record whether GFX was still alive; do not treat SDMA failure as isolated without evidence.

### 4. MES not ready

**Symptoms**
- `FW: MES did not start: ...`
- `rdna3ctl mes-status` shows scheduler/queue creation failure.
- MES add/remove/suspend/resume returns not-ready/timeout.

**Likely causes**
- MES firmware missing/mismatched for GC version.
- PSP did not accept MES load or scheduler not initialized.
- KIQ/MES pipe bring-up order wrong.
- Queue VMID/doorbell/HQD state invalid.
- Previous failed run left MES in partial state.

**What to capture**
- `rdna3ctl mes-status`, `rdna3ctl gfx-status`, `rdna3ctl psp`, `rdna3ctl ip`.
- Whether `RDNA3PSPLoadAll` was enabled and PSP full load succeeded.
- Log lines: `MES`, `KIQ`, `ADD_QUEUE`, `REMOVE_QUEUE`.

**Safe recovery**
- Do not run MES/N48N compute submits after MES start failure.
- If CP is healthy but MES is not, limit testing to non-MES paths and record the split.
- Cold boot before retrying MES after a partial start.
- Roll back to stage without MES-dependent tests.

### 5. DMUB blank screen

**Symptoms**
- Display goes black/flickers after enabling `RDNA3DMUBLoad=true`.
- System may still be alive over SSH.
- `rdna3ctl dcn`/`rdna3ctl psp` may still respond remotely.

**Likely causes**
- DMCUB restart disrupts active scanout.
- Wrong DMCUB blob for DMU revision.
- DMUB mailbox/PHY command path incompatible on this card/VBIOS.
- DCN state not preserved across DMUB start.

**What to capture**
- Remote `rdna3ctl dcn`, `rdna3ctl psp`, `rdna3ctl dump`, `log show`.
- DMU revision from `rdna3ctl ip`.
- Whether display recovered without reboot, and after how long.

**Safe recovery**
- Prefer SSH capture first; do not blindly type commands on a black screen.
- If SSH is unavailable, power-cycle.
- Boot with `RDNA3DMUBLoad=false` (or `RDNA3Bringup=false`).
- Do not combine DMUB experiments with first-time CP/SDMA bring-up.

### 6. VM fault storm

**Symptoms**
- Repeated `VM fault` / IH fault logs.
- `rdna3ctl ih` fault counters climb rapidly.
- System becomes sluggish, unresponsive, or black-screens.

**Likely causes**
- Invalid GART/VMID mapping or wrong page size/domain.
- GPU fetched from unmapped/freed BO.
- Stale MES queue after client teardown.
- Ring/IB address wrong (GPU VA vs MC/IOVA confusion).
- DCN scanout address points to unmapped memory.

**What to capture**
- `rdna3ctl ih`, `rdna3ctl gmc`, `rdna3ctl rings`, `rdna3ctl gfx-status`, `rdna3ctl sdma-status`.
- Fault address/vmid/hub/client from logs.
- Last submit/display action before storm.

**Safe recovery**
- Stop submissions immediately; do not retry the same command.
- If the driver has storm throttling/recovery, let it quiesce and capture counters.
- If faults continue, cold boot.
- Before retry: validate BO mapping, VMID, queue teardown, and scanout addresses in mock tests.

### 7. Hang / black screen after load

**Symptoms**
- System freezes during/after `kmutil load`, `rdna3ctl fw`, smoke test, or display command.
- No SSH, no cursor, hard reset required.

**Likely causes**
- Bad register write / unsupported sequence for this ASIC.
- PSP/CP/SDMA/MES/DMUB entered unrecoverable state.
- Display scanout programmed to invalid address/timing.

**What to capture (after reboot)**
- Previous boot's logs if preserved (`log show --last boot` may help; also check panic reports).
- Exact last stage/command/flags.
- Whether issue reproduces from cold boot with same flags.

**Safe recovery**
- Use Recovery/Panic Medic as described above.
- Reinstall read-only build (`RDNA3Bringup=false`).
- Reproduce only with one stage delta and remote log capture armed.

## Flag rollback matrix

| Problem area | First rollback |
|---|---|
| Any instability | `RDNA3Bringup=false` (full read-only baseline) |
| PSP manual load issues | `RDNA3PSPLoad=false`, `RDNA3PSPLoadAll=false` |
| Full PSP autoload issues | keep `RDNA3Bringup=true`, set `RDNA3PSPLoadAll=false` |
| DMUB/display issues | `RDNA3DMUBLoad=false` |
| ReBAR experiments | `RDNA3RebarResize=false` |
| GFX/MES/SDMA after autoload | disable smoke/submit commands; keep evidence; cold boot |

## Reporting checklist

When opening an issue/PR note, include:
- Card model, PCI ID/rev, VBIOS (if known).
- macOS version/build, host model (Hackintosh/x86_64), commit hash.
- Kext flags per stage.
- BAR0/ReBAR/VRAM sizes, SOS offset.
- Stage/result table (A-D) with PASS/FAIL/SKIP.
- Attached logs/dumps from `tools/collect-bringup.sh`.
- Explicit statement if no real hardware was available (do not imply HW validation).
