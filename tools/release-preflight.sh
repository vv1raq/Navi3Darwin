#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
if [[ "$(uname -s)" != Darwin ]]; then
  echo "release-preflight requires macOS with Xcode; use CI's macOS job" >&2
  exit 2
fi

"$ROOT/tools/build-repro.sh"
PROFILE=dev SIGN_IDENTITY=- REQUIRE_RELEASE_ARTIFACTS=1 \
  "$ROOT/tools/package-macos.sh" --profile=dev

DIST_DIR="${DIST_DIR:-$ROOT/dist}"
ARCHIVE="$DIST_DIR/Navi3Darwin-dev.tar.gz"
test -s "$ARCHIVE"
(cd "$DIST_DIR" && shasum -a 256 "$(basename "$ARCHIVE")" > SHA256SUMS)
printf 'commit=%s\narchive=%s\nhardware_validation=not_claimed\n' \
  "$(git -C "$ROOT" rev-parse HEAD)" "$(basename "$ARCHIVE")" \
  > "$DIST_DIR/release-preflight.txt"
echo "Release package checked: $ARCHIVE"
