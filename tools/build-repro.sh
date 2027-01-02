#!/usr/bin/env bash
set -euo pipefail
# Reproducible build entrypoint. Pins key env vars and records metadata.
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build}"
mkdir -p "$BUILD_DIR"

export SOURCE_DATE_EPOCH="${SOURCE_DATE_EPOCH:-$(git -C "$ROOT" log -1 --pretty=%ct 2>/dev/null || date +%s)}"
export CARGO_INCREMENTAL=0
export RUSTFLAGS="${RUSTFLAGS:-}"

META="$BUILD_DIR/build-metadata.txt"
{
  echo "commit=$(git -C "$ROOT" rev-parse HEAD 2>/dev/null || echo unknown)"
  if date -u -d "@$SOURCE_DATE_EPOCH" +%Y-%m-%dT%H:%M:%SZ >/dev/null 2>&1; then
    BUILD_DATE="$(date -u -d "@$SOURCE_DATE_EPOCH" +%Y-%m-%dT%H:%M:%SZ)"
  else
    BUILD_DATE="$(python3 -c 'import datetime, os; print(datetime.datetime.fromtimestamp(int(os.environ["SOURCE_DATE_EPOCH"]), datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"))')"
  fi
  echo "date=$BUILD_DATE"
  echo "source_date_epoch=$SOURCE_DATE_EPOCH"
  echo "uname=$(uname -a 2>/dev/null || echo unknown)"
  echo "cc=${CC:-cc}"
  echo "rustc=$(rustc --version 2>/dev/null || echo unknown)"
  echo "cargo=$(cargo --version 2>/dev/null || echo unknown)"
} | tee "$META"

make -C "$ROOT" test-c
( cd "$ROOT/runtime" && cargo test )
( cd "$ROOT/runtime" && cargo build --release --features accel )

echo "metadata: $META"
