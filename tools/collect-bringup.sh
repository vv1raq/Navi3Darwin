#!/usr/bin/env bash
set -euo pipefail

# Collect a bring-up evidence bundle for Navi3Darwin (macOS).
# Read-only: only runs status/diagnostic commands and captures logs.
#
# Usage:
#   tools/collect-bringup.sh [--stage NAME] [--out DIR] [--runtime PATH]
#                            [--last DURATION] [--no-log] [--boot-only] [--panic FILE]
#
# Files written into DIR (default: ~/rdna3-bringup):
#   <stage>/meta.txt, displays.txt, ioreg.txt, loaded.txt, flags.txt
#   <stage>/<stage>-log.txt, <stage>-dump.txt, <stage>-<command>.txt
#
# The KEXT remains in whatever mode it was loaded in; this script never
# changes bring-up flags or writes GPU registers.

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
STAGE="stage"
OUT_ROOT="${HOME}/rdna3-bringup"
RUNTIME=""
LAST="10m"
CAPTURE_LOG=1
BOOT_ONLY=0
PANIC_FILE=""

usage() {
  sed -n '1,20p' "$0"
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --stage|-s) STAGE="${2:-}"; shift 2 ;;
    --out|-o) OUT_ROOT="${2:-}"; shift 2 ;;
    --runtime|-r) RUNTIME="${2:-}"; shift 2 ;;
    --last|-l) LAST="${2:-}"; shift 2 ;;
    --no-log) CAPTURE_LOG=0; shift ;;
    --boot-only) BOOT_ONLY=1; shift ;;
    --panic) PANIC_FILE="${2:?missing panic report}"; shift 2 ;;
    --help|-h) usage; exit 0 ;;
    *) echo "Unknown arg: $1" >&2; exit 2 ;;
  esac
done

die() { echo "ERROR: $*" >&2; exit 1; }

[[ -n "$STAGE" && "$STAGE" != "." && "$STAGE" != ".." ]] || die "invalid stage name"
[[ "$STAGE" =~ ^[A-Za-z0-9._-]+$ ]] || die "stage name may only contain letters, digits, '.', '_' and '-'"
if [[ -n "$PANIC_FILE" ]]; then
  [[ -f "$PANIC_FILE" && -r "$PANIC_FILE" ]] || die "unreadable panic report"
fi
[[ "$(uname -s)" == "Darwin" ]] || die "this collector is macOS-only"

if [[ "$BOOT_ONLY" == 0 && -z "$RUNTIME" ]]; then
  if [[ -x "$ROOT/runtime/target/release/rdna3ctl" ]]; then
    RUNTIME="$ROOT/runtime/target/release/rdna3ctl"
  elif command -v rdna3ctl >/dev/null 2>&1; then
    RUNTIME="$(command -v rdna3ctl)"
  else
    echo "rdna3ctl not found; collecting boot evidence only" >&2
    BOOT_ONLY=1
  fi
fi
[[ "$BOOT_ONLY" == 1 || -x "$RUNTIME" ]] || die "runtime is not executable: $RUNTIME"

OUT="$OUT_ROOT/$STAGE"
umask 077
mkdir -p "$OUT_ROOT"
# Preserve previous captures when a boot stage is repeated.
if ! mkdir "$OUT" 2>/dev/null; then
  OUT=$(mktemp -d "$OUT_ROOT/$STAGE.XXXXXX")
fi

echo "==> collecting $STAGE into $OUT"
echo "    runtime: $RUNTIME"

# --- host / driver metadata ----------------------------------------------------
{
  echo "date: $(date -u '+%Y-%m-%dT%H:%M:%SZ')"
  echo "stage: $STAGE"
  echo "boot_session: $(sysctl -n kern.bootsessionuuid 2>/dev/null || echo unknown)"
  echo "hostname: $(hostname)"
  echo "uname: $(uname -a)"
  echo "sw_vers:"
  sw_vers 2>&1 || true
  echo "commit: $(git -C "$ROOT" rev-parse HEAD 2>/dev/null || echo unknown)"
  echo "dirty:"
  git -C "$ROOT" status --short 2>/dev/null || true
} > "$OUT/meta.txt"

ioreg -r -c RDNA3Driver -l > "$OUT/ioreg.txt" 2>&1 || true
LOG_INPUT=/dev/null
if [[ "$CAPTURE_LOG" -eq 1 ]]; then
  if /usr/bin/log show --last "$LAST" --style compact --predicate 'eventMessage CONTAINS "RDNA3"' \
      > "$OUT/$STAGE-log.txt" 2>&1; then
    LOG_INPUT="$OUT/$STAGE-log.txt"
  else
    echo "    log unavailable (see $STAGE-log.txt)" >&2
  fi
fi
{
  awk -f "$ROOT/tools/boot-summary.awk" "$LOG_INPUT" "$OUT/ioreg.txt"
  if [[ -n "$PANIC_FILE" ]]; then
    cp "$PANIC_FILE" "$OUT/previous-boot.panic"
    awk -f "$ROOT/tools/panic-summary.awk" < "$OUT/previous-boot.panic"
  fi
} | tee "$OUT/boot-summary.txt"
if [[ "$BOOT_ONLY" == 1 ]]; then exit 0; fi
system_profiler SPDisplaysDataType > "$OUT/displays.txt" 2>&1 || true
{ kmutil showloaded 2>&1 || true; } | grep -i RDNA3 > "$OUT/loaded.txt" || true

KEXT="/Library/Extensions/RDNA3Driver.kext"
if [[ -f "$KEXT/Contents/Info.plist" ]]; then
  {
    echo "# $KEXT/Contents/Info.plist"
    plutil -p "$KEXT/Contents/Info.plist" 2>&1 || true
  } > "$OUT/flags.txt"
else
  echo "not installed at $KEXT" > "$OUT/flags.txt"
fi

# --- read-only runtime status commands ----------------------------------------
run_capture() {
  local name="$1"; shift
  local rc=0
  {
    echo "# rdna3ctl $*"
    "$RUNTIME" "$@" 2>&1
  } > "$OUT/$STAGE-$name.txt" || rc=$?
  if [[ "$rc" -ne 0 ]]; then
    echo "    $name: exit $rc (saved to $STAGE-$name.txt)"
  else
    echo "    $name: ok"
  fi
}

run_capture info info
run_capture ip ip
run_capture gmc gmc
run_capture smu smu
run_capture psp psp
run_capture dcn dcn
run_capture ih ih
run_capture rings rings
run_capture gfx-status gfx-status
run_capture mes-status mes-status
run_capture sdma-status sdma-status
run_capture dump dump

echo "==> done: $OUT"
ls -1 "$OUT" | sed 's/^/    /'
