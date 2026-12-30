#!/usr/bin/env bash
set -euo pipefail

# Navi3Darwin installer (macOS).
# Installs RDNA3Driver.kext (and optional Metal plugin / rdna3ctl).
#
# DOES NOT disable SIP, does not modify OpenCore config, and does not change
# system security settings.
#
# Usage examples:
#   sudo ./tools/install-macos.sh --kext ./build/.../RDNA3Driver.kext --target system
#   sudo ./tools/install-macos.sh --kext ./dist/.../kext/RDNA3Driver.kext --target efi --efi /Volumes/EFI
#   ./tools/install-macos.sh --kext ./RDNA3Driver.kext --target efi --dry-run
#
# Targets:
#   system  - installs to /Library/Extensions (legacy/system kext flow; requires kmutil/SIP policy as applicable)
#   efi     - copies kext to EFI/OC/Kexts (OpenCore/Hackintosh; you must also add/enable it in config.plist)

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PROFILE="dev"
TARGET="system"            # system|efi
KEXT=""
METAL_PLUGIN=""
RUNTIME_BIN=""
EFI_MOUNT=""               # e.g. /Volumes/EFI
OC_KEXTS_DIR=""            # override: <EFI>/EFI/OC/Kexts
KEXT_DEVICE="${KEXT_DEVICE:-0x747E}"
SKIP_CHECK=0
DRY_RUN=0

usage() { sed -n '1,40p' "$0"; }

while [[ $# -gt 0 ]]; do
  case "$1" in
    --profile) PROFILE="${2:-}"; shift 2 ;;
    --target) TARGET="${2:-}"; shift 2 ;;
    --kext) KEXT="${2:-}"; shift 2 ;;
    --metal-plugin) METAL_PLUGIN="${2:-}"; shift 2 ;;
    --runtime-bin) RUNTIME_BIN="${2:-}"; shift 2 ;;
    --efi) EFI_MOUNT="${2:-}"; shift 2 ;;
    --oc-kexts) OC_KEXTS_DIR="${2:-}"; shift 2 ;;
    --device) KEXT_DEVICE="${2:-}"; shift 2 ;;
    --skip-check) SKIP_CHECK=1; shift ;;
    --dry-run) DRY_RUN=1; shift ;;
    -h|--help) usage; exit 0 ;;
    *) echo "Unknown arg: $1" >&2; usage; exit 2 ;;
  esac
done

run() {
  echo "+ $*"
  if [[ "$DRY_RUN" -eq 0 ]]; then
    "$@"
  fi
}

need_cmd() {
  command -v "$1" >/dev/null 2>&1 || { echo "Missing required command: $1" >&2; exit 1; }
}

if [[ "$(uname -s)" != "Darwin" ]]; then
  echo "This installer is macOS-only." >&2
  exit 1
fi

case "$TARGET" in
  system|efi) ;;
  *) echo "Invalid --target: $TARGET (expected system or efi)" >&2; exit 2 ;;
esac

if [[ -z "$KEXT" && -z "$METAL_PLUGIN" && -z "$RUNTIME_BIN" ]]; then
  echo "Nothing to install. Specify --kext and/or --metal-plugin and/or --runtime-bin." >&2
  exit 2
fi

if [[ "$DRY_RUN" -eq 0 && "$TARGET" == "system" && $EUID -ne 0 ]]; then
  echo "Run as root (sudo) for --target system." >&2
  exit 1
fi

detect_efi_mount() {
  if [[ -n "$EFI_MOUNT" ]]; then
    return 0
  fi
  if [[ -d "/Volumes/EFI" ]]; then
    EFI_MOUNT="/Volumes/EFI"
    return 0
  fi
  # Try to find a mounted EFI volume.
  local m
  m="$(ls -1d /Volumes/EFI* 2>/dev/null | head -n 1 || true)"
  if [[ -n "$m" && -d "$m" ]]; then
    EFI_MOUNT="$m"
    return 0
  fi
  return 1
}

echo "==> Navi3Darwin install"
echo "    profile: $PROFILE"
echo "    target:  $TARGET"
echo "    dry-run: $DRY_RUN"
echo "    kext:    ${KEXT:-<none>}"
echo "    plugin:  ${METAL_PLUGIN:-<none>}"
echo "    runtime: ${RUNTIME_BIN:-<none>}"

if [[ -n "$KEXT" ]]; then
  [[ -d "$KEXT" ]] || { echo "KEXT not found: $KEXT" >&2; exit 2; }
  if [[ "$SKIP_CHECK" -eq 0 ]]; then
    "$ROOT/tools/check-kext-bundle.sh" --kext "$KEXT" --device "$KEXT_DEVICE"
  fi

  if [[ "$TARGET" == "system" ]]; then
    need_cmd kmutil
    run rm -rf /Library/Extensions/RDNA3Driver.kext
    run cp -R "$KEXT" /Library/Extensions/RDNA3Driver.kext
    run chown -R root:wheel /Library/Extensions/RDNA3Driver.kext
    run chmod -R 755 /Library/Extensions/RDNA3Driver.kext
    run kmutil install --volume-root / --update-all
    echo "NOTE: KEXT loading depends on macOS policy/SIP/kext consent. Do not bypass security settings blindly."
  else
    if [[ -z "$OC_KEXTS_DIR" ]]; then
      if ! detect_efi_mount; then
        echo "EFI volume not found. Mount EFI and pass --efi /Volumes/EFI (or pass --oc-kexts /path/to/EFI/OC/Kexts)." >&2
        exit 2
      fi
      OC_KEXTS_DIR="$EFI_MOUNT/EFI/OC/Kexts"
    fi
    [[ -d "$OC_KEXTS_DIR" ]] || { echo "OpenCore Kexts dir not found: $OC_KEXTS_DIR" >&2; exit 2; }
    echo "    efi:     $EFI_MOUNT"
    echo "    oc dir:  $OC_KEXTS_DIR"
    run rm -rf "$OC_KEXTS_DIR/RDNA3Driver.kext"
    run cp -R "$KEXT" "$OC_KEXTS_DIR/RDNA3Driver.kext"
    run sync
    echo "NOTE: KEXT copied to OpenCore Kexts. You must also add/enable RDNA3Driver.kext in EFI/OC/config.plist and reboot."
    echo "NOTE: This project is pre-alpha and may panic/reboot. Keep a known-good EFI backup."
  fi
fi

if [[ -n "$METAL_PLUGIN" ]]; then
  [[ -d "$METAL_PLUGIN" ]] || { echo "Metal plugin not found: $METAL_PLUGIN" >&2; exit 2; }
  run mkdir -p /Library/Metal
  run rm -rf "/Library/Metal/$(basename "$METAL_PLUGIN")"
  run cp -R "$METAL_PLUGIN" /Library/Metal/
fi

if [[ -n "$RUNTIME_BIN" ]]; then
  [[ -f "$RUNTIME_BIN" ]] || { echo "Runtime binary not found: $RUNTIME_BIN" >&2; exit 2; }
  run mkdir -p /usr/local/bin
  run install -m 0755 "$RUNTIME_BIN" /usr/local/bin/rdna3ctl
fi

echo "==> install complete"
