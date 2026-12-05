# AIM Toolkit

Windows x64 source tree for AIM Toolkit (Arsenal Image Mounter Toolkit), based on the supplied source snapshot and the Phase 1–4 changes in this repository.

## Included components

- `RamDyn` — dynamic RAM-disk proxy process.
- `RamDiskUI` — disk management and monitoring UI.
- `MountImg` — image mounting UI.
- `AIMtk-Dlg`, `AIMtk-svc`, and `install` — toolkit UI, service, and installer configuration sources.
- `inc` — shared headers, including telemetry/control protocol version 3.
- `DEVELOPMENT_NOTES_*.md` — implementation notes for monitoring, persistence, NUMA placement, and live resizing.

The Phase 4 change adds online growth for a narrow supported configuration: AIM-created dynamic RAM disks with one MBR partition formatted as NTFS. It does not support image-backed disks, GPT, multiple partitions, non-NTFS filesystems, or shrinking. Read `DEVELOPMENT_NOTES_PHASE4_RESIZE.md` before testing or deploying it.

## Build

The component build scripts expect the 64-bit **MSVCRT** MinGW-w64 MCF toolchain in a `mingw64` directory at the root of the source drive. The supplied `readme.txt` identifies MinGW-w64 16.0.1 and provides the original toolchain download.

On Windows, extract that toolchain so the directory layout is `X:\mingw64\bin\gcc.exe`, where `X:` is the same drive as this checkout. Then run:

```bat
comp_all.bat
```

The individual component scripts are in each component directory. The CI build uses the same pinned 16.0.1 x64 MSVCRT toolchain referenced by the supplied project README and invokes those scripts through `scripts/build-windows.ps1`.

## GitHub Actions

`.github/workflows/windows-ci.yml` runs on pushes, pull requests, and manual dispatch. It:

1. Runs source-contract checks for the shared telemetry ABI and the Phase 4 control path.
2. Downloads the project-specified x64 MSVCRT compiler, builds all six executables, and verifies that each output is a 64-bit Windows PE image.
3. Publishes the executables as a workflow artifact.

These checks are not a substitute for runtime testing of a kernel-backed RAM disk. The hosted build job does not install the Arsenal Image Mounter driver or perform live disk resizing. That requires a dedicated Windows 10 x64 test machine with the matching signed driver and the runtime test matrix in `DEVELOPMENT_NOTES_PHASE4_RESIZE.md`.

## Driver dependency

The toolkit source references the Arsenal Image Mounter API. The driver source and driver package are maintained separately by the Arsenal Image Mounter project; see the dependency information in `readme.txt`. This repository does not claim to build or sign the kernel driver.

## Release packaging

`make_release.bat` also expects the Arsenal Image Mounter driver package and command-line tools in the `files` directory, and 7-Zip. The CI workflow intentionally builds the six toolkit executables only; it does not create a redistributable installer package.

## Licensing

No new license is asserted here. Preserve the copyright and license notices present in the original files. The original `readme.txt` describes the source files without copyright notices as unrestricted, but that statement should not be applied to third-party driver material or files carrying their own notices.
