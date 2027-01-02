#!/usr/bin/env bash
set -euo pipefail

# Reproducible-ish packaging helper for macOS.
# Builds kext/runtime/metal plugin artifacts, optionally signs/notarizes.
#
# Usage:
#   ./tools/package-macos.sh --dry-run
#   PROFILE=dev SIGN_IDENTITY='-' ./tools/package-macos.sh
#   PROFILE=prod SIGN_IDENTITY='Developer ID Application: ...' NOTARY_PROFILE=AC_PROFILE ./tools/package-macos.sh

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build}"
DIST_DIR="${DIST_DIR:-$ROOT/dist}"
PROFILE="${PROFILE:-dev}"          # dev|prod
SIGN_IDENTITY="${SIGN_IDENTITY:-}" # '-' for ad-hoc dev, Developer ID for prod
NOTARY_PROFILE="${NOTARY_PROFILE:-}" # keychain profile for notarytool
REQUIRE_RELEASE_ARTIFACTS="${REQUIRE_RELEASE_ARTIFACTS:-0}"
DRY_RUN=0

for arg in "$@"; do
  case "$arg" in
    --dry-run) DRY_RUN=1 ;;
    --profile=*) PROFILE="${arg#*=}" ;;
    --help|-h)
      sed -n '1,40p' "$0"; exit 0 ;;
    *) echo "Unknown arg: $arg" >&2; exit 2 ;;
  esac
done

run() {
  echo "+ $*"
  if [[ "$DRY_RUN" -eq 0 ]]; then
    "$@"
  fi
}

mkdir -p "$BUILD_DIR" "$DIST_DIR"

echo "==> Navi3Darwin package"
echo "    profile: $PROFILE"
echo "    build:   $BUILD_DIR"
echo "    dist:    $DIST_DIR"
echo "    dry-run: $DRY_RUN"
if [[ "$REQUIRE_RELEASE_ARTIFACTS" == 1 && "$(uname -s)" != "Darwin" ]]; then
  echo "ERROR: release artifact validation requires macOS and Xcode" >&2
  exit 2
fi

# 1) Host tests / build checks
run make -C "$ROOT" test-c
run bash -lc "cd '$ROOT/runtime' && cargo test"
run bash -lc "cd '$ROOT/runtime' && cargo build --release --features accel"

# 2) Metal plugin (requires macOS SDK; optional in dry-run on non-mac)
if [[ "$(uname -s)" == "Darwin" ]]; then
  run make -C "$ROOT" test-metal-plugin
  run make -C "$ROOT" BUILD="$BUILD_DIR" metal-plugin-bundle
else
  echo "SKIP metal-plugin-bundle: requires macOS"
fi

# 3) KEXT build (macOS/Xcode only; never auto-load)
if [[ "$(uname -s)" == "Darwin" ]]; then
  run xcodebuild -project "$ROOT/RDNA3Driver.xcodeproj" -scheme RDNA3Driver -configuration Release \
    -derivedDataPath "$BUILD_DIR/DerivedData" CODE_SIGNING_ALLOWED=NO build
else
  echo "SKIP xcodebuild: requires macOS"
fi

# 4) Assemble dist payload
PKG_NAME="Navi3Darwin-${PROFILE}"
PKG_ROOT="$BUILD_DIR/$PKG_NAME"
run rm -rf "$PKG_ROOT"
run mkdir -p "$PKG_ROOT"/{kext,runtime,metal-plugin,docs,tools}

# Copy docs/manifests (always safe)
run cp "$ROOT/README.md" "$ROOT/LICENSE" "$PKG_ROOT/"
run cp "$ROOT/docs/support-matrix.md" "$ROOT/docs/hw-validation-matrix.md" \
  "$ROOT/docs/DRIVER.md" "$ROOT/docs/BRINGUP_RX7800XT.md" "$ROOT/docs/BRINGUP_RX7900XT.md" \
  "$ROOT/docs/RECOVERY_RUNBOOK.md" "$PKG_ROOT/docs/"
run cp "$ROOT/tools/check-kext-bundle.sh" "$ROOT/tools/collect-bringup.sh" \
  "$ROOT/tools/boot-summary.awk" "$ROOT/tools/panic-summary.awk" "$PKG_ROOT/tools/"

# Copy runtime binary if built
CARGO_TARGET_DIR="$(cd "$ROOT/runtime" && cargo metadata --format-version 1 --no-deps 2>/dev/null | sed -n 's/.*"target_directory":"\([^"]*\)".*/\1/p')"
CARGO_TARGET_DIR="${CARGO_TARGET_DIR:-$ROOT/runtime/target}"
if [[ -f "$CARGO_TARGET_DIR/release/rdna3ctl" ]]; then
  run cp "$CARGO_TARGET_DIR/release/rdna3ctl" "$PKG_ROOT/runtime/"
fi
if [[ -f "$CARGO_TARGET_DIR/release/librdna3.a" ]]; then
  run cp "$CARGO_TARGET_DIR/release/librdna3.a" "$PKG_ROOT/runtime/"
fi

# Copy metal plugin bundle if built
if [[ -d "$BUILD_DIR/Navi3MetalPlugin.metalplugin" ]]; then
  run cp -R "$BUILD_DIR/Navi3MetalPlugin.metalplugin" "$PKG_ROOT/metal-plugin/"
fi

# Only consume products of this build unless explicitly overridden.
KEXT_PATH="$BUILD_DIR/DerivedData/Build/Products/Release/RDNA3Driver.kext"
KEXT_PATH="${KEXT_PATH_OVERRIDE:-$KEXT_PATH}"
if [[ -d "$KEXT_PATH" || "$DRY_RUN" == 1 ]]; then
  run cp -R "$KEXT_PATH" "$PKG_ROOT/kext/"
  # Verify the built bundle (plist, binary, all firmware blobs, no runtime/tests).
  # Dry-run only prints the check; it needs the real bundle present.
  if [[ -d "$PKG_ROOT/kext/RDNA3Driver.kext" ]]; then
    run "$ROOT/tools/check-kext-bundle.sh" --kext "$PKG_ROOT/kext/RDNA3Driver.kext" \
      --device "${KEXT_DEVICE:-0x747E}"
  fi
else
  if [[ "$REQUIRE_RELEASE_ARTIFACTS" == 1 ]]; then
    echo "ERROR: release package is missing RDNA3Driver.kext" >&2
    exit 1
  fi
  echo "WARNING: RDNA3Driver.kext not found in DerivedData; package will not contain a KEXT"
fi

if [[ "$REQUIRE_RELEASE_ARTIFACTS" == 1 ]]; then
  [[ -d "$PKG_ROOT/metal-plugin/Navi3MetalPlugin.metalplugin" ]] || { echo "ERROR: release package is missing the Metal plugin" >&2; exit 1; }
  [[ -f "$PKG_ROOT/runtime/rdna3ctl" ]] || { echo "ERROR: release package is missing rdna3ctl" >&2; exit 1; }
  [[ -f "$PKG_ROOT/runtime/librdna3.a" ]] || { echo "ERROR: release package is missing librdna3.a" >&2; exit 1; }
  run python3 "$ROOT/tools/check-release.py" "$PKG_ROOT"
  for device in 0x744C 0x747E 0x7480 0x7483; do
    run "$ROOT/tools/check-kext-bundle.sh" --kext "$PKG_ROOT/kext/RDNA3Driver.kext" --device "$device"
  done
fi

# 5) Sign (explicit identity required for prod)
if [[ "$PROFILE" == "prod" ]]; then
  if [[ -z "$SIGN_IDENTITY" ]]; then
    echo "ERROR: PROFILE=prod requires SIGN_IDENTITY" >&2
    exit 2
  fi
fi

if [[ -n "$SIGN_IDENTITY" && "$(uname -s)" == "Darwin" ]]; then
  if [[ -d "$PKG_ROOT/kext/RDNA3Driver.kext" ]]; then
    run codesign --force --deep --options runtime --sign "$SIGN_IDENTITY" "$PKG_ROOT/kext/RDNA3Driver.kext"
    run codesign --verify --deep --strict --verbose=2 "$PKG_ROOT/kext/RDNA3Driver.kext"
  fi
  if [[ -d "$PKG_ROOT/metal-plugin/Navi3MetalPlugin.metalplugin" ]]; then
    run codesign --force --deep --options runtime --sign "$SIGN_IDENTITY" "$PKG_ROOT/metal-plugin/Navi3MetalPlugin.metalplugin"
  fi
  if [[ -f "$PKG_ROOT/runtime/rdna3ctl" ]]; then
    run codesign --force --options runtime --sign "$SIGN_IDENTITY" "$PKG_ROOT/runtime/rdna3ctl"
  fi
fi

# 6) Archive
ARCHIVE="$DIST_DIR/$PKG_NAME.tar.gz"
run tar -C "$BUILD_DIR" -czf "$ARCHIVE" "$PKG_NAME"
echo "==> artifact: $ARCHIVE"

# 7) Notarize (prod only, requires credentials/profile)
if [[ "$PROFILE" == "prod" && -n "$NOTARY_PROFILE" && "$(uname -s)" == "Darwin" ]]; then
  run xcrun notarytool submit "$ARCHIVE" --keychain-profile "$NOTARY_PROFILE" --wait
  echo "NOTE: staple applies to app/bundle/pkg/dmg containers, not plain tar.gz; ship a signed pkg/dmg for stapling."
fi

echo "==> done"
