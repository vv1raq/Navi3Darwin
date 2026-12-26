#!/usr/bin/env bash
set -euo pipefail

# Development/prod installation helper for Navi3Darwin artifacts.
# DOES NOT disable SIP or change system security settings.
#
# Usage:
#   sudo ./tools/install-macos.sh --profile dev --kext ./build/.../RDNA3Driver.kext
#   sudo ./tools/install-macos.sh --profile prod --kext /path/RDNA3Driver.kext --metal-plugin /path/Navi3MetalPlugin.metalplugin
#
# Before installing, the KEXT is verified by tools/check-kext-bundle.sh for the
# target device (default 0x747E / RX 7800 XT); override with --device 0x744C,
# 0x7480 etc. Pass --skip-check only for an intentional custom bundle.

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PROFILE="dev"
KEXT=""
METAL_PLUGIN=""
RUNTIME_BIN=""
KEXT_DEVICE="${KEXT_DEVICE:-0x747E}"
SKIP_CHECK=0
DRY_RUN=0

while [[ $# -gt 0 ]]; do
  case "$1" in
    --profile) PROFILE="$2"; shift 2 ;;
    --kext) KEXT="$2"; shift 2 ;;
    --metal-plugin) METAL_PLUGIN="$2"; shift 2 ;;
    --runtime-bin) RUNTIME_BIN="$2"; shift 2 ;;
    --device) KEXT_DEVICE="$2"; shift 2 ;;
    --skip-check) SKIP_CHECK=1; shift ;;
    --dry-run) DRY_RUN=1; shift ;;
    -h|--help) sed -n '1,60p' "$0"; exit 0 ;;
    *) echo "Unknown arg: $1" >&2; exit 2 ;;
  esac
done

run() { echo "+ $*"; if [[ "$DRY_RUN" -eq 0 ]]; then "$@"; fi; }

if [[ "$(uname -s)" != "Darwin" ]]; then
  echo "This installer is macOS-only." >&2
  exit 1
fi

if [[ "$DRY_RUN" -eq 0 && $EUID -ne 0 ]]; then
  echo "Run as root (sudo) for system install." >&2
  exit 1
fi

echo "==> Navi3Darwin install (profile=$PROFILE)"
echo "    kext: $KEXT"
echo "    metal plugin: $METAL_PLUGIN"
echo "    runtime: $RUNTIME_BIN"

if [[ -n "$KEXT" ]]; then
  [[ -d "$KEXT" ]] || { echo "KEXT not found: $KEXT" >&2; exit 2; }
  if [[ "$SKIP_CHECK" -eq 0 ]]; then
    "$ROOT/tools/check-kext-bundle.sh" --kext "$KEXT" --device "$KEXT_DEVICE"
  fi
  run rm -rf /Library/Extensions/RDNA3Driver.kext
  run cp -R "$KEXT" /Library/Extensions/RDNA3Driver.kext
  run chown -R root:wheel /Library/Extensions/RDNA3Driver.kext
  run chmod -R 755 /Library/Extensions/RDNA3Driver.kext
  run kmutil install --volume-root / --update-all
  echo "NOTE: KEXT loading depends on macOS policy/SIP/kext consent. Do not bypass security settings blindly."
fi

if [[ -n "$METAL_PLUGIN" ]]; then
  [[ -d "$METAL_PLUGIN" ]] || { echo "Metal plugin not found: $METAL_PLUGIN" >&2; exit 2; }
  run mkdir -p /Library/Metal
  run rm -rf "/Library/Metal/$(basename "$METAL_PLUGIN")"
  run cp -R "$METAL_PLUGIN" /Library/Metal/
fi

if [[ -n "$RUNTIME_BIN" ]]; then
  [[ -f "$RUNTIME_BIN" ]] || { echo "Runtime binary not found: $RUNTIME_BIN" >&2; exit 2; }
  run install -m 0755 "$RUNTIME_BIN" /usr/local/bin/rdna3ctl
fi

echo "==> install complete"
