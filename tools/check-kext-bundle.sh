#!/usr/bin/env bash
set -euo pipefail

# Verify that a built RDNA3Driver.kext is a complete, kernel-only bundle:
#   - Contents/MacOS/<executable> exists, is executable and is a Mach-O binary
#   - Contents/Info.plist parses and has the required driver/bring-up keys
#   - all bundled firmware blobs plus LICENSE.amdgpu are in Contents/Resources
#   - the firmware set required for the selected GPU is present
#   - no runtime libraries, tests or Metal plugin leaked into the KEXT
#
# Usage:
#   tools/check-kext-bundle.sh [--kext PATH] [--device 0x747E]
#   tools/check-kext-bundle.sh /path/to/RDNA3Driver.kext

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
KEXT=""
DEVICE="0x747E"

usage() {
  sed -n '1,25p' "$0"
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --kext|-k) KEXT="${2:-}"; shift 2 ;;
    --device|-d) DEVICE="${2:-}"; shift 2 ;;
    --help|-h) usage; exit 0 ;;
    -*) echo "Unknown arg: $1" >&2; exit 2 ;;
    *)
      if [[ -z "$KEXT" ]]; then KEXT="$1"; shift; else echo "Unexpected arg: $1" >&2; exit 2; fi ;;
  esac
done

if [[ -z "$KEXT" ]]; then
  KEXT="$(find "$HOME/Library/Developer/Xcode/DerivedData" -name 'RDNA3Driver.kext' -type d 2>/dev/null | head -n 1 || true)"
fi

die() { echo "ERROR: $*" >&2; exit 1; }
ok()  { echo "  OK  $*"; }

[[ -n "$KEXT" ]] || die "KEXT not specified and none found in DerivedData; pass --kext PATH"
[[ -d "$KEXT" ]] || die "not a directory: $KEXT"

# Normalize 747e / 0x747E -> 747e
DEV="${DEVICE#0x}"; DEV="${DEV#0X}"; DEV="$(printf '%s' "$DEV" | tr 'A-F' 'a-f')"

case "$DEV" in
  747e|7470)
    FAMILY="navi32"; PSP_SMU="13_0_10"; GC="11_0_3"; SDMA="6_0_3"; VCN="4_0_0" ;;
  7448|744c)
    FAMILY="navi31"; PSP_SMU="13_0_0";  GC="11_0_0"; SDMA="6_0_0"; VCN="4_0_0" ;;
  7480|7481|7483|7489)
    FAMILY="navi33"; PSP_SMU="13_0_7";  GC="11_0_2"; SDMA="6_0_2"; VCN="4_0_4" ;;
  *)
    die "unsupported device 0x$DEV (expected 0x747E, 0x744C or 0x7480/0x7483)" ;;
esac

CONTENTS="$KEXT/Contents"
PLIST="$CONTENTS/Info.plist"
RES="$CONTENTS/Resources"
MACOS="$CONTENTS/MacOS"

echo "==> KEXT bundle check: $KEXT"
echo "    target: 0x$DEV ($FAMILY)"

# --- Info.plist -----------------------------------------------------------------
[[ -f "$PLIST" ]] || die "missing $PLIST"

echo "==> Info.plist"
if command -v python3 >/dev/null 2>&1; then
  python3 - "$PLIST" "$DEV" <<'PY'
import plistlib, sys
plist_path, dev = sys.argv[1], sys.argv[2].lower()
with open(plist_path, "rb") as f:
    p = plistlib.load(f)
def fail(msg):
    print(f"ERROR: Info.plist: {msg}", file=sys.stderr)
    sys.exit(1)
def need(d, key, typ, where="Info.plist"):
    if key not in d:
        fail(f"{where} missing key {key}")
    if not isinstance(d[key], typ):
        fail(f"{where} key {key} has unexpected type {type(d[key]).__name__}")
    return d[key]
if need(p, "CFBundleIdentifier", str) == "":
    fail("empty CFBundleIdentifier")
if need(p, "CFBundleExecutable", str) != "RDNA3Driver":
    fail("CFBundleExecutable must be RDNA3Driver")
if need(p, "CFBundlePackageType", str) != "KEXT":
    fail("CFBundlePackageType must be KEXT")
pers = need(p, "IOKitPersonalities", dict)
if "RDNA3Driver" not in pers or not isinstance(pers["RDNA3Driver"], dict):
    fail("missing IOKitPersonalities.RDNA3Driver")
drv = pers["RDNA3Driver"]
need(drv, "IOClass", str)
if drv["IOClass"] != "RDNA3Driver":
    fail("IOClass must be RDNA3Driver")
need(drv, "IOProviderClass", str)
match = need(drv, "IOPCIMatch", str).lower().split()
if f"0x{dev}1002" not in match:
    fail(f"IOPCIMatch does not claim 0x{dev}1002")
for key in ("RDNA3SafeProbe", "RDNA3EnablePM", "RDNA3EnableAccelerator",
            "RDNA3EnableBACO", "RDNA3EnableVCN", "RDNA3EnableRT",
            "RDNA3EnableAzalia", "RDNA3EnableACP",
            "RDNA3Bringup", "RDNA3PSPLoad", "RDNA3PSPLoadAll", "RDNA3DMUBLoad"):
    if key not in drv:
        fail(f"missing bring-up key IOKitPersonalities.RDNA3Driver.{key}")
    if not isinstance(drv[key], bool):
        fail(f"{key} must be a boolean")
if any(k in drv for k in ("MetalPluginName", "MetalPluginClassName", "IOAcceleratorFamily", "RDNA3AcceleratorReady")):
    fail("driver personality must not publish the accelerator before initialization")
accel = need(pers, "RDNA3Accelerator", dict)
if need(accel, "IOPropertyMatch", dict).get("RDNA3AcceleratorReady") is not True:
    fail("accelerator personality is missing the readiness gate")
print("  Mode:", "PCI-only" if drv["RDNA3SafeProbe"] else
      ("hardware bring-up" if drv["RDNA3Bringup"] else "MMIO discovery"))
libs = need(p, "OSBundleLibraries", dict)
for lib in ("com.apple.iokit.IOPCIFamily", "com.apple.kpi.iokit",
            "com.apple.kpi.libkern", "com.apple.kpi.mach"):
    if lib not in libs:
        fail(f"OSBundleLibraries missing {lib}")
PY
  ok "plist parses and required keys are present"
else
  command -v plutil >/dev/null 2>&1 || die "python3 or plutil is required to inspect Info.plist"
  plutil -lint "$PLIST" >/dev/null
  for key in CFBundleIdentifier CFBundleExecutable CFBundlePackageType IOKitPersonalities OSBundleLibraries RDNA3SafeProbe RDNA3EnablePM RDNA3EnableAccelerator RDNA3AcceleratorReady; do
    grep -q "<key>$key</key>" "$PLIST" || die "Info.plist missing $key"
  done
  ok "plutil lint + key presence"
fi

# --- executable -----------------------------------------------------------------
[[ -d "$MACOS" ]] || die "missing $MACOS"
BIN="$MACOS/RDNA3Driver"
[[ -f "$BIN" ]] || die "missing executable $BIN"
[[ -x "$BIN" ]] || die "not executable: $BIN"
MAGIC="$(od -An -tx1 -N4 "$BIN" | tr -d ' \n')"
case "$MAGIC" in
  cffaedfe|cefaedfe|cafebabe|bebafeca)
    ok "Mach-O executable present ($BIN, magic $MAGIC)" ;;
  *)
    die "binary does not look like Mach-O (magic $MAGIC): $BIN" ;;
esac
if [[ "$(uname -s)" == "Darwin" ]] && command -v file >/dev/null 2>&1; then
  FILE_OUT="$(file -b "$BIN" | head -n 1)"
  [[ "$FILE_OUT" == *Mach-O* ]] || die "file(1) says not Mach-O: $FILE_OUT"
  ok "$FILE_OUT"
fi
# The kext must not carry runtime/test/Metal artifacts next to the driver binary.
for bad in "$MACOS"/*; do
  [[ -e "$bad" ]] || continue
  base="$(basename "$bad")"
  [[ "$base" == "RDNA3Driver" ]] || die "unexpected file in Contents/MacOS: $base"
done
ok "Contents/MacOS contains only the driver binary"

# --- bundle layout / forbidden components --------------------------------------
for entry in "$CONTENTS"/*; do
  [[ -e "$entry" ]] || continue
  base="$(basename "$entry")"
  case "$base" in
    Info.plist|MacOS|Resources|_CodeSignature) ;;
    *) die "unexpected entry in Contents: $base" ;;
  esac
done
ok "Contents layout contains no runtime/plugin/test components"

# --- firmware resources ---------------------------------------------------------
[[ -d "$RES" ]] || die "missing $RES"

REQ=(
  "psp_${PSP_SMU}_sos.bin"
  "smu_${PSP_SMU}.bin"
  "sdma_${SDMA}.bin"
  "gc_${GC}_pfp.bin"
  "gc_${GC}_me.bin"
  "gc_${GC}_mec.bin"
  "gc_${GC}_mes_2.bin"
  "gc_${GC}_mes1.bin"
  "gc_${GC}_imu.bin"
  "gc_${GC}_rlc.bin"
  "vcn_${VCN}.bin"
  "dcn_3_2_0_dmcub.bin"
  "dcn_3_2_1_dmcub.bin"
  "LICENSE.amdgpu"
)

echo "==> Resources"
for f in "${REQ[@]}"; do
  path="$RES/$f"
  [[ -f "$path" ]] || die "missing required bundle resource: $f"
  [[ -s "$path" ]] || die "empty required bundle resource: $f"
done
ok "${#REQ[@]} required files present for 0x$DEV"

# Every source blob in driver/kext/Resources must be staged in the bundle.
SRC_RES="$ROOT/driver/kext/Resources"
if [[ -d "$SRC_RES" ]]; then
  missing=0
  while IFS= read -r -d '' src; do
    base="$(basename "$src")"
    cmp -s "$src" "$RES/$base" || { echo "ERROR: missing or mismatched resource $base" >&2; missing=1; }
  done < <(find "$SRC_RES" -maxdepth 1 -type f -print0)
  [[ "$missing" -eq 0 ]] || exit 1
  ok "all resources from driver/kext/Resources are bundled"
fi

# Reject unexpected files/artifacts in Resources (allow .bin, LICENSE, _CodeSignature keeps out).
for entry in "$RES"/*; do
  [[ -e "$entry" ]] || continue
  base="$(basename "$entry")"
  case "$base" in
    *.bin|LICENSE.amdgpu) ;;
    *) die "unexpected file in Contents/Resources: $base" ;;
  esac
done
ok "Resources contains only firmware (.bin) and LICENSE.amdgpu"

# Optional header validation if the host test binary was built.
if [[ -x "$ROOT/build/test_fw_resources" ]]; then
  "$ROOT/build/test_fw_resources" "$RES"
  ok "firmware headers validated by build/test_fw_resources"
else
  echo "  NOTE build/test_fw_resources not built; skipping header validation (run 'make test-c')"
fi

echo "==> KEXT bundle OK: 0x$DEV ($FAMILY), ${#REQ[@]} required resources"
