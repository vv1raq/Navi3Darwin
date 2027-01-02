# Build / Packaging / Release

## Reproducible build

Use the same commit and record metadata:

```bash
./tools/build-repro.sh
```

This sets `SOURCE_DATE_EPOCH` from the git commit timestamp, disables Cargo incremental builds, runs `make test-c`, and builds the Rust runtime (`--features accel`). Metadata is written to `build/build-metadata.txt`.

## Artifacts

- `RDNA3Driver.kext` (macOS, Xcode build) - kernel driver.
- `rdna3ctl` / `librdn3_runtime.a` (Rust runtime) - userspace tools/ABI.
- `Navi3MetalPlugin.metalplugin` (macOS) - Metal plugin bundle.

## Packaging (macOS)

Dry run (safe, no signing):

```bash
./tools/package-macos.sh --dry-run
```

Dev (ad-hoc signature):

```bash
PROFILE=dev SIGN_IDENTITY='-' ./tools/package-macos.sh
```

Prod (Developer ID + notarization):

```bash
PROFILE=prod SIGN_IDENTITY='Developer ID Application: TEAM' NOTARY_PROFILE=AC_PROFILE ./tools/package-macos.sh
```

Notes:
- The script does not disable SIP or load the kext.
- When a built `RDNA3Driver.kext` is found, packaging runs `tools/check-kext-bundle.sh` against the staged bundle (set `KEXT_DEVICE=0x744C` or `0x7480` to validate another target; default is `0x747E`).
- Notarization submission is supported for the archive; for stapling ship a signed `.pkg`/`.dmg`.
- Secrets (Apple ID / notary profile / certificates) must come from CI secrets or local keychain, never from the repo.

## Installation (macOS)

```bash
sudo ./tools/install-macos.sh --profile dev --kext /path/RDNA3Driver.kext
sudo ./tools/install-macos.sh --profile prod --kext /path/RDNA3Driver.kext --metal-plugin /path/Navi3MetalPlugin.metalplugin --runtime-bin /path/rdna3ctl
```

The installer copies artifacts into system locations and runs `kmutil install`. It does not modify SIP or security policy.

## CI

GitHub Actions workflow: `.github/workflows/ci.yml`.

- Linux: `make test-c` (gcc/clang), ASan/UBSan, `cargo test`.
- macOS: C tests, Rust tests, Metal plugin syntax check, KEXT build + bundle check, packaging dry-run.
- Windows: clang build+run of C tests.

## Release checklist

Run `tools/release-preflight.sh` on macOS with Xcode installed. It runs the
reproducible build and host tests, builds the KEXT/runtime/plugin, rejects a
package missing any of those payloads, validates the KEXT against Navi 31/32/33
resource catalogs, and writes `dist/SHA256SUMS` plus `dist/release-preflight.txt`.
The macOS CI job runs this gate and uploads the package as an artifact.

The preflight proves build and mock-test readiness. It does not claim hardware
validation. Before calling a hardware path supported, update
`docs/hw-validation-matrix.md` with dated evidence from that GPU. Current Navi
31/32/33 hardware rows remain TODO, so release notes must say that bring-up has
not been validated on physical cards.

After CI is green:

1. Update `docs/support-matrix.md` and `docs/hw-validation-matrix.md` from evidence.
2. Confirm ABI layout/selector tests pass.
3. Build a production package with `PROFILE=prod`, sign it with Developer ID,
   notarize it, and staple the `.pkg`/`.dmg` container.
4. Publish release notes with commit hash, PCI IDs, known limitations, checksum,
   and hardware-validation status.
