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
echo 'Boot summary tests passed'
