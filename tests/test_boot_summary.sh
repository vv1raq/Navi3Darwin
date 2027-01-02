#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
bash -n tools/collect-bringup.sh
report=$(awk -f tools/boot-summary.awk <<'LOG'
kernel RDNA3: BOOT seq=1 device=0x0000 stage=pci-probe state=begin rc=0
kernel RDNA3: BOOT seq=2 device=0x744c stage=mes state=failed rc=-8
kernel RDNA3: BOOT seq=3 device=0x744c stage=mes-stop state=failed rc=-5
kernel RDNA3: BOOT cleanup=retained failed=1 ih=0
kernel RDNA3: BOOT seq=1 device=0x0000 stage=pci-probe state=begin rc=0
kernel RDNA3: BOOT seq=2 device=0x744c stage=pci-only state=ready rc=0
kernel RDNA3: BOOT seq=1 device=0x0000 stage=pci-probe state=begin rc=0
    | "RDNA3BootStage" = "pci-probe"
LOG
)
grep -q 'First failure: .*stage=mes state=failed rc=-8' <<<"$report"
[[ $(grep -c 'First failure:' <<<"$report") == 1 ]]
grep -q 'DMA resources retained' <<<"$report"
grep -q 'Safe probe only' <<<"$report"
grep -q 'No completion recorded' <<<"$report"
grep -q '"RDNA3BootStage" = "pci-probe"' <<<"$report"
awk -f tools/boot-summary.awk /dev/null | grep -q 'Driver state unknown'
panic=$(awk -f tools/panic-summary.awk <<'LOG'
{"panicString":"panic(cpu 0)\nKernel Extensions in backtrace:\n org.example.RDNA3Driver(1)\n"}
LOG
)
grep -q 'in the kernel extension backtrace' <<<"$panic"
grep -q 'Last stage unknown' <<<"$panic"
printf 'loaded kexts\nRDNA3Driver\n' | awk -f tools/panic-summary.awk | grep -q 'outside a recognized backtrace'
events=$(awk -f tools/boot-summary.awk <<'LOG'
RDNA3: BOOT seq=1 device=0x744c stage=gfx-fence state=begin rc=0
RDNA3: BOOT fence=gfx value=1 rc=0
RDNA3: BOOT seq=2 device=0x744c stage=recovery-stop state=begin rc=0
RDNA3: BOOT seq=3 device=0x744c stage=recovery state=ready rc=0
RDNA3: BOOT seq=1 device=0x744c stage=gfx-fence state=begin rc=0
RDNA3: BOOT fence=gfx value=4294967297 rc=0
RDNA3: BOOT seq=2 device=0x744c stage=engines state=ready rc=0
LOG
)
grep -q 'GFX completion unconfirmed' <<<"$events"
grep -q 'GFX completion: value=4294967297' <<<"$events"
echo 'Boot summary tests passed'
