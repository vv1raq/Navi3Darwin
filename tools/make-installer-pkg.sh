#!/usr/bin/env bash
set -euo pipefail

# Build a macOS installer .pkg for Navi3Darwin (KEXT + optional components).
# The pkg installs RDNA3Driver.kext to /Library/Extensions.
# It does NOT disable SIP, modify OpenCore config, or load the kext.
#
# Usage:
#   ./tools/make-installer-pkg.sh --kext build/DerivedData/Build/Products/Release/RDNA3Driver.kext
#   ./tools/make-installer-pkg.sh --kext path/to/RDNA3Driver.kext --version 0.0.1e

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
KEXT=""
VERSION="${VERSION:-0.0.1e}"
OUT_DIR="${OUT_DIR:-$ROOT/dist}"
IDENTIFIER="com.vv1raq.navi3darwin.driver"
DRY_RUN=0

usage() { sed -n '1,20p' "$0"; }

while [[ $# -gt 0 ]]; do
  case "$1" in
    --kext) KEXT="${2:-}"; shift 2 ;;
    --version) VERSION="${2:-}"; shift 2 ;;
    --out-dir) OUT_DIR="${2:-}"; shift 2 ;;
    --identifier) IDENTIFIER="${2:-}"; shift 2 ;;
    --dry-run) DRY_RUN=1; shift ;;
    -h|--help) usage; exit 0 ;;
    *) echo "Unknown arg: $1" >&2; usage; exit 2 ;;
  esac
done

run() { echo "+ $*"; if [[ "$DRY_RUN" -eq 0 ]]; then "$@"; fi; }

if [[ "$(uname -s)" != "Darwin" ]]; then
  echo "This script requires macOS (pkgbuild)." >&2
  exit 1
fi
command -v pkgbuild >/dev/null 2>&1 || { echo "pkgbuild not found (install Xcode / CLT)." >&2; exit 1; }

if [[ -z "$KEXT" ]]; then
  KEXT="$(find "$ROOT/build/DerivedData" -name 'RDNA3Driver.kext' -type d 2>/dev/null | head -n 1 || true)"
fi
[[ -n "$KEXT" && -d "$KEXT" ]] || { echo "KEXT not found. Pass --kext /path/to/RDNA3Driver.kext" >&2; exit 2; }

"$ROOT/tools/check-kext-bundle.sh" --kext "$KEXT" --device "${KEXT_DEVICE:-0x747E}"

PKGROOT="$ROOT/build/pkgroot"
rm -rf "$PKGROOT"
mkdir -p "$PKGROOT/Library/Extensions" "$OUT_DIR"
cp -R "$KEXT" "$PKGROOT/Library/Extensions/RDNA3Driver.kext"

PKG="$OUT_DIR/Navi3Darwin-${VERSION}.pkg"
run pkgbuild \
  --root "$PKGROOT" \
  --identifier "$IDENTIFIER" \
  --version "$VERSION" \
  --install-location / \
  --ownership recommended \
  "$PKG"

echo "==> pkg: $PKG"
echo "NOTE: pkg installs to /Library/Extensions. For OpenCore/Hackintosh use tools/install-macos.sh --target efi."
