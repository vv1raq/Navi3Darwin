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

1. `make test` (or CI green on all platforms).
2. Update `docs/support-matrix.md` and `docs/hw-validation-matrix.md`.
3. Confirm no ABI layout/selector drift (`runtime` proto tests pass).
4. Build/package with `PROFILE=prod` and sign.
5. Notarize and staple the distributable container.
6. Publish release notes with commit hash, supported PCI IDs, known limitations.
7. Attach test logs and (when available) hardware validation evidence.