# RX 7900 XT validation for 0.0.2

Hardware results are pending. Use a test Mac with a known working fallback
EFI and an independent display path. Record the commit, macOS build,
PCI ID, firmware versions and selected flags with each run.

1. Build on macOS and run `make check-kext KEXT_DEVICE=0x744C`. Confirm
   the physical card reports this ID before proceeding.
2. Keep `RDNA3SafeProbe=true` and other features disabled. Power off, boot
   and capture the cold boot. Restart and capture again. Expect
   `stage=pci-only state=ready`. Neither run should publish the accelerator.
3. Set only `RDNA3SafeProbe=false` for discovery. Repeat both captures
   with fresh stage names. Require valid IP discovery and MMHUB readback.
   Stop on a degraded result, missing device or unexpected restart.
4. On the test system, enable `RDNA3Bringup` and observe the firmware
   state. A waiting state requires firmware. For the packaged PSP path,
   enable `RDNA3PSPLoad` and `RDNA3PSPLoadAll` with the validated bundle.
   Require a completed GFX fence and `stage=engines state=ready` before
   testing recovery. Record SDMA verification and interrupt fallback separately.
5. Follow the [recovery runbook](RECOVERY_RUNBOOK.md). Check for a fresh
   fence and `stage=recovery state=ready` on the PSP path. Direct firmware
   mode requires a reload. Stop on retained DMA or failed shutdown.

Run each command after its corresponding boot, from the checkout.

```bash
bash tools/collect-bringup.sh --boot-only --stage cold-pci --last 10m
bash tools/collect-bringup.sh --boot-only --stage restart-pci --last 10m
```

After an unexpected reboot, restore the fallback EFI. Supply a saved
panic report when available. Keep the previous boot and current registry
results separate. A missing marker leaves the failing stage unknown.

```bash
bash tools/collect-bringup.sh --boot-only --stage failure --last 1h --panic /path/to/report.panic
```

Exercise missing firmware, MMIO loss and timeout cases with the mock
targets `make test-c test-kext`. Record physical results separately in
[the hardware matrix](hw-validation-matrix.md).
