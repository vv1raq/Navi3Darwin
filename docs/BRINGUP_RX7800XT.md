# RX 7800 XT (Navi 32, `0x747E`) bring-up runbook

Target: AMD Radeon RX 7800 XT / Navi 32, PCI ID `1002:747e`, macOS x86_64
Hackintosh (PCIe dGPUs are not supported on Apple Silicon).

**Status: host-side checks only. None of this has run on real hardware.**
There is no graphics/display bring-up guarantee and no stability guarantee:
a wrong write can hang the GPU, black-screen the boot display or panic the
kernel. Use a test machine or a recovery boot, keep backups, and capture logs
at every stage. Start with [PCI-only Safe Probe](RECOVERY_RUNBOOK.md#pci-only-first-boot)
using device `0x747E`. Keep the default `RDNA3SafeProbe=true` for that test.

Related docs:
- [DRIVER.md](DRIVER.md) - architecture, register paths and firmware catalog.
- [hw-validation-matrix.md](hw-validation-matrix.md) - test IDs and reporting template.
- [support-matrix.md](support-matrix.md) - what is supported vs gated.
- [RECOVERY_RUNBOOK.md](RECOVERY_RUNBOOK.md) - failure diagnostics, safe commands, flag rollback, recovery boot.

## 1. Bundled firmware for Navi 32

`driver/kext/Resources/` contains 34 `.bin` blobs covering Navi 31/32/33 plus
`LICENSE.amdgpu`. The build copies them into
`RDNA3Driver.kext/Contents/Resources/`. For `0x747E` the relevant set is:

| IP block (IP discovery) | Expected version | Bundled file(s) |
|---|---|---|
| MP0 (PSP) | v13.0.10 | `psp_13_0_10_sos.bin` |
| MP1 (SMU) | v13.0.10 | `smu_13_0_10.bin` |
| SDMA0 | v6.0.3 | `sdma_6_0_3.bin` |
| GC | v11.0.3 | `gc_11_0_3_rlc.bin`, `gc_11_0_3_pfp.bin`, `gc_11_0_3_me.bin`, `gc_11_0_3_mec.bin`, `gc_11_0_3_mes_2.bin`, `gc_11_0_3_mes1.bin`, `gc_11_0_3_imu.bin` |
| VCN | v4.0.0 | `vcn_4_0_0.bin` |
| DMU / DCN | v3.2.0 or v3.2.1 | `dcn_3_2_0_dmcub.bin`, `dcn_3_2_1_dmcub.bin` |

Notes:
- The kext builds resource names from the live IP discovery fields
  (`psp_<MP0 maj>_<MP0 min>_<MP0 rev>_sos.bin`, `smu_<MP1 ...>.bin`,
  `sdma_<SDMA0 ...>.bin`, `gc_<GC ...>_<role>.bin`, `vcn_<VCN ...>.bin`,
  `dcn_3_2_<DMU rev>_dmcub.bin`). If a card reports different IP versions, the
  resource name will not exist and `FW: missing ...` is logged. Do **not**
  enable `RDNA3PSPLoadAll` on such a card until the catalog and bundle are updated.
- The `dcn_3_2_1_dmcub.bin` header reports IP major/minor `3.0` (upstream quirk);
  selection is by DMU revision, not by the header IP minor. The host resource
  test only enforces the IP major for DMUB blobs.
- `gc_*_mes_2.bin` is the MES scheduler image (`mes_firmware_header_v1_0`);
  `gc_*_mes1.bin` is the KIQ image.

Host-side pre-flight (no GPU required):

```bash
make test-c
./build/test_fw_resources driver/kext/Resources
```

`tests/test_fw_resources.c` reads every `.bin` in `driver/kext/Resources`,
validates the header layout for its kind (PSP SOS + CRC, SMU v2.1, SDMA v2.0
two thread segments, RLC v2.x, RS64 PFP/ME/MEC, MES v1.0, IMU, VCN v1.x, and
DMCUB/DMUB v1.x), verifies the header IP version matches the file name, and
cross-checks every catalog kind (including MES, MES_KIQ and IMU) for
`0x744C`/`0x747E`/`0x7480`/`0x7483` against the actual files and discovery-style
file naming.

## 2. Build and verify the KEXT (host)

```bash
make test-c
xcodebuild -project RDNA3Driver.xcodeproj -scheme RDNA3Driver \
  -configuration Release CODE_SIGNING_ALLOWED=NO build
./tools/check-kext-bundle.sh --device 0x747E
```

`tools/install-macos.sh` runs the same bundle check automatically before copying
a KEXT (use `--device 0x744C` or `0x7480` to validate another target, or
`--skip-check` only for an intentional custom bundle).

The bundle checker can also be run through `make check-kext` (pass
`KEXT_DEVICE=0x747E` by default, or `KEXT=/path/to/RDNA3Driver.kext` to check a
specific build). It verifies:

- `Contents/Info.plist` parses and has required bundle keys, the PCI match for
  the selected device, all bring-up flags (boolean) and its `OSBundleLibraries`;
- `Contents/MacOS/RDNA3Driver` exists, is executable and is a Mach-O binary,
  and no other files sit in `Contents/MacOS`;
- only kernel-mode layout (`Info.plist`, `MacOS`, `Resources`, optional
  `_CodeSignature`) is present - no runtime, Rust staticlib, tests or Metal
  plugin;
- all 13 `.bin` files needed by `0x747E` plus `LICENSE.amdgpu` exist, every
  source blob from `driver/kext/Resources` was staged, and no unexpected files
  are in `Contents/Resources`;
- firmware headers are re-validated with `build/test_fw_resources` when that
  host binary exists.

The built KEXT is unsigned (`CODE_SIGNING_ALLOWED=NO`). On a stock SIP-enabled
system an unsigned KEXT will not load: sign it with a Developer ID / approved
kernel extension setup, or use a dedicated development machine with relaxed
kext policy. Do not blindly disable SIP. The runtime (`rdna3ctl`) and the Metal
plugin are packaged separately and are not part of the KEXT.

## 3. Install, load, change flags

Convenience installer (see `tools/install-macos.sh`):

```bash
sudo ./tools/install-macos.sh --profile dev \
  --kext /path/to/RDNA3Driver.kext \
  --runtime-bin /path/to/rdna3ctl
```

Manual flow:

```bash
sudo rm -rf /Library/Extensions/RDNA3Driver.kext
sudo cp -R /path/to/RDNA3Driver.kext /Library/Extensions/
sudo chown -R root:wheel /Library/Extensions/RDNA3Driver.kext
sudo chmod -R 755 /Library/Extensions/RDNA3Driver.kext
sudo kmutil install --volume-root / --update-all
sudo kmutil print-diagnostics --bundle-path /Library/Extensions/RDNA3Driver.kext
sudo kmutil load --bundle-path /Library/Extensions/RDNA3Driver.kext
kmutil showloaded | grep -i RDNA3
ioreg -r -c RDNA3Driver -l
```

To change bring-up flags for the next load, either edit
`driver/kext/Info.plist` and rebuild (recommended, reproducible), or patch the
installed development copy:

```bash
PLIST=/Library/Extensions/RDNA3Driver.kext/Contents/Info.plist
sudo /usr/libexec/PlistBuddy -c "Set :IOKitPersonalities:RDNA3Driver:RDNA3Bringup true" "$PLIST"
# or: sudo /usr/libexec/PlistBuddy -c "Set :IOKitPersonalities:RDNA3Driver:RDNA3PSPLoadAll true" "$PLIST"
plutil -p "$PLIST" | grep -E 'RDNA3(Bringup|PSPLoad|PSPLoadAll|DMUBLoad)'
```

Editing a signed bundle invalidates its signature; for a development build
re-sign ad hoc (`sudo codesign --force --deep --sign - ...`) after editing, or
rebuild with the desired flags. After changing the bundle, reinstall/update the
kernel collection and unload/reload the KEXT:

```bash
sudo kmutil install --volume-root / --update-all
sudo kmutil unload --bundle-path /Library/Extensions/RDNA3Driver.kext
sudo kmutil load --bundle-path /Library/Extensions/RDNA3Driver.kext
```

Flags (all in `IOKitPersonalities:RDNA3Driver`):

| Flag | Effect |
|---|---|
| `RDNA3SafeProbe` | Defaults to true. Only boolean false permits discovery and user clients. |
| `RDNA3Bringup` | Enables hardware bring-up after discovery and catalog validation. |
| `RDNA3EnablePM` | Opt into power management after PSP, GFX, rings, GMC and SMU are ready, including deferred bring-up. |
| `RDNA3EnableAccelerator` | Publish the experimental accelerator once GFX passes a fence test and the rings and GMC are ready. |
| `RDNA3EnableBACO` | Experimental cold restart under the [recovery runbook](RECOVERY_RUNBOOK.md) conditions. Off by default. |
| `RDNA3PSPLoad` | Route PFP/ME/MEC/IMU and DMUB loads through the PSP (`LOAD_IP_FW`). |
| `RDNA3PSPLoadAll` | With `RDNA3PSPLoad`, load the whole bundled set in `Start()` via PSP (`rdna3_psp_load_all()`). |
| `RDNA3DMUBLoad` | Load and start `dcn_3_2_N_dmcub.bin` (restarts DMCUB; may blank boot display). |
| `RDNA3RebarResize`, `RDNA3RebarMB` | Optional BAR0 resize; leave `false` for this runbook. |

## 4. Log and evidence capture

Start a live log stream before loading (separate terminal):

```bash
log stream --style compact --predicate 'eventMessage CONTAINS "RDNA3"'
```

At the end of each stage save a timestamped bundle:

```bash
mkdir -p ~/rdna3-bringup
log show --last 10m --style compact --predicate 'eventMessage CONTAINS "RDNA3"' \
  > ~/rdna3-bringup/stageN.log
rdna3ctl dump ~/rdna3-bringup/stageN-dump.txt
git rev-parse HEAD > ~/rdna3-bringup/commit.txt
sw_vers > ~/rdna3-bringup/sw_vers.txt
ioreg -r -c RDNA3Driver -l > ~/rdna3-bringup/ioreg.txt
system_profiler SPDisplaysDataType > ~/rdna3-bringup/displays.txt
```

`rdna3ctl dump` is read-only and covers basic info, IP summary, rings, GFX,
SDMA, MES and IH counters. Capture the individual `psp`, `gmc`, `smu`, `dcn`,
`ip`, `gfx-status`, `mes-status`, `sdma-status`, `rings`, `ih` outputs as
listed below. Set `RDNA3_TRACE=/path/trace.jsonl` on a `rdna3ctl` invocation if
firmware/submit metadata tracing is wanted.

`tools/collect-bringup.sh` automates the whole collection (read-only status
commands, `dump`, `log show`, `ioreg`, `sw_vers` and installed flags):

```bash
tools/collect-bringup.sh --stage stageA --last 10m
# -> ~/rdna3-bringup/stageA/
```

Pass `--runtime /path/to/rdna3ctl` if it is not on `PATH` or in
`runtime/target/release/`.

## 5. Stage A - IP discovery (`RDNA3Bringup=false`)

After the PCI-only test, explicitly set `RDNA3SafeProbe=false` for this and
subsequent stages. Keep all other flags false for Stage A. This step may enable
PCI memory decoding and writes MMIO index registers to read VRAM. Load it and record:

```bash
rdna3ctl info
rdna3ctl ip
rdna3ctl dcn
rdna3ctl dump ~/rdna3-bringup/stageA-dump.txt
log show --last 5m --style compact --predicate 'eventMessage CONTAINS "RDNA3"' \
  > ~/rdna3-bringup/stageA.log
```

Expected in `stageA.log`:
- `RDNA3: GPU 1002:747e rev .., MMIO BAR..` and BAR sizes;
- `RDNA3: IP discovery: ... IPs` and one `  <IP>(id) #n vX.Y.Z ...` line per block;
- `RDNA3: VRAM aperture: fb_start 0x..., ... MB BAR0 visible`;
- `RDNA3: PSP, SMU and GMC skipped (discovery mode)`.

Check `rdna3ctl ip` against the table in section 1. Key rows to confirm before
any bring-up stage:

```
MP0        #0 v13.0.10 ...
MP1        #0 v13.0.10 ...
SDMA0      #0 v6.0.3 ...
GC         #0 v11.0.3 ...
UVD/VCN    #0 v4.0.0 ...
DMU        #0 v3.2.0 or v3.2.1 ...
```

If any of these differ, **stop here** and open an issue with the full `ip`
output and `stageA.log`; do not proceed to PSP/SMU/DMUB loading with mismatched
firmware.

## 6. Stage B - `RDNA3Bringup=true`, PSP probe and manual SOS

Set only:

```
RDNA3Bringup   = true
RDNA3PSPLoad   = false
RDNA3PSPLoadAll= false
RDNA3DMUBLoad  = false
```

Reload the KEXT and capture:

```bash
rdna3ctl psp
rdna3ctl gmc
rdna3ctl smu
rdna3ctl dcn
rdna3ctl dump ~/rdna3-bringup/stageB-dump.txt
log show --last 5m --style compact --predicate 'eventMessage CONTAINS "RDNA3"' \
  > ~/rdna3-bringup/stageB.log
```

`Start()` now probes PSP (`InitPSP`). Two cases:

**B1 - SOS already running** (VBIOS left it running, `C2PMSG_81` non-zero):
- log shows `RDNA3: PSP: MP0 at 0x..., C2PMSG_35=..., C2PMSG_81=..., SOS alive`
  and `RDNA3: PSP: SOS firmware version 0x...`;
- `Start()` then runs `InitGMC()` and `ProbeSMU()`;
- log should show GMC init (aperture/GART) and `RDNA3: SMU: MP1 v13.0... at ...`;
- `rdna3ctl psp`, `gmc`, `smu` should succeed. Record the version and values.

**B2 - SOS not running** (`C2PMSG_81 == 0`):
- log shows `RDNA3: PSP SOS is not running; upload card-specific PSP SOS blob ...`;
- GMC and SMU are deferred; `rdna3ctl gmc`/`smu` return not-ready.
- Pick a safe 1 MiB-aligned VRAM offset inside the BAR0-visible window that
  does not overlap an active DCN scanout surface (check `rdna3ctl dcn`).
  The driver refuses to overwrite active VRAM scanout ranges and fails closed
  if DCN readback fails. Example for BAR0 >= 256 MB:

```bash
rdna3ctl fw driver/kext/Resources/psp_13_0_10_sos.bin 0x08000000
```

The host stages the full `.bin` in a DMA slot; the driver validates the SOS
descriptor and CRC, copies the payload through BAR0, and boots PSP from
`fb_start + offset`. On success the command prints the new PSP block and the
driver runs `InitGMC()` + `ProbeSMU()` once.

```bash
rdna3ctl psp
rdna3ctl gmc
rdna3ctl smu
rdna3ctl dcn
log show --last 5m --style compact --predicate 'eventMessage CONTAINS "RDNA3"' \
  > ~/rdna3-bringup/stageB2.log
```

Record the exact offset, BAR0 size, PSP status/version, and the log lines
`RDNA3: PSP: SOS booted from VRAM ...` / `PSP VRAM firmware load failed ...`.
If PSP times out or the log reports a bad size/CRC/MC address, stop and report.

On a successful manual SOS upload, the driver now completes the bring-up that
`Start()` deferred: it runs `InitGMC()`, then `LoadAllFirmware()` if
`RDNA3PSPLoad` + `RDNA3PSPLoadAll` are enabled, `ProbeSMU()`, `LoadDMUB()` if
`RDNA3DMUBLoad` is enabled, then `InitRings()` and `StartFirmware()` when the
PSP firmware load succeeded. So stage B with all optional flags false only
brings up GMC + SMU; stage C/D can also be reached by uploading the SOS after a
deferred start without reloading the KEXT (with the corresponding flags set).
Check the log lines from section 7/8 after the SOS boot; if `LoadAllFirmware()`
fails, `StartFirmware()` is skipped and `FW: full load failed ...` is logged.

## 7. Stage C - full PSP firmware load (`RDNA3PSPLoadAll`)

Only after stage B succeeded and `0x747E` IP versions matched the bundle.
Set:

```
RDNA3Bringup   = true
RDNA3PSPLoad   = true
RDNA3PSPLoadAll= true
RDNA3DMUBLoad  = false
```

Reload the KEXT. With the SOS alive at `Start()`, the KEXT:

1. `InitPSP()` -> `InitGMC()`;
2. `LoadAllFirmware()` requests every required blob from
   `Contents/Resources` using live IP discovery versions, plus optional SMU
   and VCN, then runs `rdna3_psp_ring_init()` / `rdna3_psp_load_all()`
   (TOC, TMR, images, `AUTOLOAD_RLC`);
3. `ProbeSMU()`, then `InitRings()` and `StartFirmware()` (doorbell routing,
   MES boot and scheduler init, SDMA0 fence smoke, PFP/ME/MEC adopt + start,
   GFX ring fence smoke).

If the SOS was not alive at `Start()` (stage B used a manual upload), the same
steps 1-3 run immediately after that successful `rdna3ctl fw ...` upload; no
KEXT reload is required provided `RDNA3PSPLoadAll` was already enabled.

Expected success log lines (exact ordering may vary slightly):

```
RDNA3: FW: PSP loaded all firmware, RLC autoload complete
RDNA3: FW: MES scheduler ready, version 0x...
RDNA3: FW: SDMA0 running
RDNA3: FW: CP running, fence ... written by the GPU
```

Failure lines to capture verbatim: `FW: missing ...`, `FW: full load failed
<rc> (type <n>, status 0x...)`, `FW: MES did not start: ...`, `FW: SDMA0 wrote
no fence: ...`, `FW: CP start failed: ...`, `FW: CP started but wrote no fence:
...`. Note that after any `LoadAllFirmware()` attempt the direct `fw-gc`
upload path is refused (`kIOReturnExclusiveAccess`) because the PSP owns the
firmware.

Capture:

```bash
rdna3ctl psp
rdna3ctl gmc
rdna3ctl smu
rdna3ctl gfx-status
rdna3ctl mes-status
rdna3ctl sdma-status
rdna3ctl rings
rdna3ctl ih
rdna3ctl dump ~/rdna3-bringup/stageC-dump.txt
log show --last 10m --style compact --predicate 'eventMessage CONTAINS "RDNA3"' \
  > ~/rdna3-bringup/stageC.log
```

Only if the stage C success lines are present and the driver did not fail,
optional explicit smoke commands (destructive/hardware, require `--bringup`):

```bash
rdna3ctl gfx-smoke --bringup 2000
rdna3ctl sdma-smoke 0 --bringup 2000
```

Do not run these before `FW: CP running` / `FW: SDMA0 running`; record the
outputs and any hangs.

## 8. Stage D - DMUB (optional, after PSP full load)

Keep stage C flags and add `RDNA3DMUBLoad = true`:

```
RDNA3Bringup   = true
RDNA3PSPLoad   = true
RDNA3PSPLoadAll= true
RDNA3DMUBLoad  = true
```

Reload. The KEXT selects `dcn_3_2_<DMU revision>_dmcub.bin` from IP discovery,
sends it through the PSP (`GFX_FW_TYPE_DMUB`) because `RDNA3PSPLoad=true`, then
loads/starts DMCUB while reserving its VRAM window.

Expected:
```
RDNA3: DMUB: PSP accepted firmware
RDNA3: DMUB: running, VRAM 0x...
```
Failure examples: `DMUB: resource ... not available in the kext bundle`,
`DMUB: PSP load failed <rc> (status 0x...), DMCUB not started`,
`DMUB: load failed <rc>`. Restarting DMCUB may drop the boot display; if the
display blanks but the system is alive, capture the log and reboot to recover.
A backdoor (unauthenticated) DMUB test with `RDNA3PSPLoad=false` and
`RDNA3DMUBLoad=true` is possible, but the PSP path is the recommended one after
stage C. In either case capture `rdna3ctl dcn`, `rdna3ctl psp`, a dump and the
log as `stageD.*`.

## 9. Result reporting

Attach to the issue/PR (see [hw-validation-matrix.md](hw-validation-matrix.md)):

- Card model, `lspci`/Windows-style PCI ID `1002:747e` and revision, VBIOS version if known;
- macOS build (`sw_vers`), commit (`git rev-parse HEAD`), KEXT flags used per stage;
- BAR0 size / ReBAR state, VRAM size, chosen SOS VRAM offset;
- Full `rdna3ctl ip` output from stage A and whether it matched section 1;
- `stageA` through `stageD` logs and dumps, including any failure lines above;
- Whether the boot display/console survived each stage and any panic/hang.

## 10. Recovery

From a black screen or boot hang, power-cycle; if the KEXT prevents boot,
boot into Recovery and remove `/Library/Extensions/RDNA3Driver.kext` (or restore
its `Info.plist` flags to `false`) and rebuild the kernel collection with
`kmutil install --volume-root /Volumes/<Volume> --update-all`. On recovery mac,
`kmutil trigger-panic-medic --volume-root /Volumes/<Volume>` disables third-party
KEXTs so the system can boot. Since all bring-up flags default to `false`,
booting with a fresh read-only KEXT (or no KEXT) should restore the baseline.

