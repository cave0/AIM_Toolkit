# AIM Toolkit

Windows x64 source tree for AIM Toolkit (Arsenal Image Mounter Toolkit), based on the supplied source snapshot and the Phase 1–4 changes in this repository.

## Included components

- `RamDyn` — dynamic RAM-disk proxy process; backing blocks are securely zeroed before explicit release to Windows.
- `DEVELOPMENT_NOTES_SECURE_ZERO.md` — zeroization scope, failure handling, and runtime test requirements.
- `RamDiskUI` — disk management and monitoring UI, including a live backing-allocation gauge.
- `DEVELOPMENT_NOTES_MEMORY_GAUGE.md` — allocation gauge semantics and Windows visual test matrix.
- `AIMtk-cli` — first-party command-line configuration listing and JSON import/export.
- `MountImg` — image mounting UI.
- `AIMtk-Dlg`, `AIMtk-svc`, and `install` — toolkit UI, service, and installer configuration sources.
- `inc` — shared headers, including telemetry/control protocol version 4.
- `DEVELOPMENT_NOTES_*.md` — implementation notes for monitoring, persistence, NUMA placement, and live resizing.

The Monitoring tab's allocation gauge compares allocated backing with configured RAM-disk capacity; it does not represent resident physical RAM. See `DEVELOPMENT_NOTES_MEMORY_GAUGE.md` for metric semantics and runtime checks.

Phase 4 supports online growth only for AIM-created dynamic RAM disks with one MBR partition formatted as NTFS. It does not support image-backed disks, GPT, multiple partitions, non-NTFS filesystems, or shrinking. Read `DEVELOPMENT_NOTES_PHASE4_RESIZE.md` before testing or deploying it.

## Build

### GitHub Actions

`.github/workflows/windows-ci.yml` runs on pushes, pull requests, and manual dispatch. It:

1. Runs source-contract tests for the shared telemetry ABI, monitoring allocation gauge, and resize control path.
2. Installs the MSYS2 **MINGW64** toolchain, which targets 64-bit Windows and links against the MSVCRT runtime.
3. Builds all seven toolkit executables and verifies that they are x64 PE files.
4. Verifies the Win10 x64 driver catalog and checks that the catalog covers the supplied INF and driver payload.
5. Creates the Windows 10 x64 `files.cab` installer payload, enforces its exact 19-member set (rejecting missing, extra, duplicate, or unparseable entries), and creates a ZIP containing that cabinet and `install.bat`; the ZIP is then checked for exact contents and matching SHA-256 hashes. Windows CI exercises both verifiers against valid and invalid fixtures.
6. Publishes the executables and release package as a workflow artifact.

The CI build now uses the MSYS2 MINGW64 distribution rather than downloading the original GCC-MCF archive from gcc-mcf.lhmouse.com. The hosted runner's previous download attempt received a Cloudflare challenge page. MINGW64 is selected because this project targets the MSVCRT runtime. This is not the exact original MCF-thread-model compiler distribution; a successful CI build will establish build compatibility with the selected MSVCRT toolchain, not binary equivalence to the original toolchain.

See the latest [GitHub Actions runs](https://github.com/cave0/AIM_Toolkit/actions).

### Local build with the original project toolchain

The original project scripts support the 64-bit MSVCRT MinGW-w64 MCF toolchain. The supplied `readme.txt` identifies the MinGW-w64 16.0.1 package at [GCC-MCF](https://gcc-mcf.lhmouse.com/).

Extract it so the directory layout is `X:\mingw64\bin\gcc.exe`, where `X:` is the same drive as the source checkout, then run:

```bat
comp_all.bat
```

The individual component build scripts are in each component directory.

### Configuration CLI

`aimtk-cli.exe` provides first-party configuration management without launching the GUI:

```powershell
.\aimtk-cli.exe list
.\aimtk-cli.exe status R: --json
.\aimtk-cli.exe status --all
.\aimtk-cli.exe status --all --jsonl
.\aimtk-cli.exe watch R:
.\aimtk-cli.exe watch R: --interval-ms 250 --jsonl
.\aimtk-cli.exe export .\aimtk-config.json
.\aimtk-cli.exe validate .\aimtk-config.json
.\aimtk-cli.exe validate .\aimtk-config.json --json
.\aimtk-cli.exe import .\aimtk-config.json
```

The `status` command reads live RAM-disk telemetry without modifying disk or configuration state; pass a drive-letter or folder mount-point path, or use `status --all` to query all configured profiles. `status --all` also reports each profile's saved synchronization result, including last-run counters and UTC timestamps, even when its telemetry mapping is unavailable. Add `--json` for one object or `status --all --jsonl` for JSON Lines, including unavailable configured mappings and a nested `synchronization` object. Use `watch R:` to stream repeated telemetry samples until Ctrl+C; its default interval is one second, configurable from 250 to 60000 ms with `--interval-ms`. Add `--jsonl` to emit one timestamped status/error object per sample for log ingestion. Use `validate --json` for a machine-readable validity result on stdout; detailed validation errors remain on stderr. The JSON configuration file contains the `AIMToolkitConfig` format, version 1, default settings, and per-slot profiles. Drive-letter slots are `A`–`Z`; folder-mount slots are `0`–`9`. Import requires an elevated terminal, validates the complete file before writing, merges only supplied recognized configuration settings, preserves unspecified values and profiles, and rolls back earlier writes if a registry write fails. It does not mount/unmount disks and excludes runtime synchronization status and monitoring telemetry. See `DEVELOPMENT_NOTES_CLI.md` for the schema and safety semantics.

## RAM-disk startup and standard folders

AIM Toolkit can create a **memory-backed RAM disk without an image file**. In the RamDisk Configuration Tool, choose the drive size and unit, select **exFAT**, choose an allocation unit size (Default, 512 B, 1 KB, 2 KB, 4 KB, 8 KB, 16 KB, 32 KB, or 64 KB), leave the image-file field empty, and enable **Launch at Windows Startup**. The `AIMtkRD` automatic-start service creates and formats the in-memory disk from the saved profile. The selected allocation unit is passed to Windows `format.com`; Windows validates the value against the filesystem and sector size. A 4 KB logical-sector profile cannot use an allocation unit smaller than one sector.

The **Create startup folders** option (enabled by default for new profiles) creates every path in the **Configure folders...** editor when an in-memory disk is mounted. Enter one relative path per line; nested folders are created automatically. The default list includes:

```text
Temp\\User
Temp\\System
AppDataLocal_Redirects\\Microsoft\\EdgeCache
AppDataLocal_Redirects\\Thinstall
AppDataLocal_Redirects\\CrashDumps
AppDataLocal_Redirects\\DjVuImager
AppDataLocal_Redirects\\Lege\\djvu_temp
AppDataLocal_Redirects\\EBWebView\\Crashpad
GBE\\backup
GBE\\output
AppDataLocal_Redirects\\.Icecream Ebook Reader\\Bookshelf
AppDataLocal_Redirects\\.Icecream Ebook Reader\\Import
```

The list is stored as the `AutoFolders` string setting, copied into drive/folder profiles, and included in CLI JSON import/export. Existing configurations without this setting use the default list. An explicitly empty list creates no folders. Paths must be relative to the RAM-disk root; absolute paths, drive prefixes, `.`/`..` traversal, reserved DOS device names, invalid Windows characters, and trailing spaces/dots are rejected. The list is bounded to 8191 characters and each path to fewer than 260 characters. Creation is idempotent and refuses to follow existing child reparse points. The checkbox disables folder creation without deleting the saved list.

Creating these directories does **not** redirect `%TEMP%`, `%TMP%`, `%LOCALAPPDATA%`, Edge, Thinstall, or CrashDumps. Configure environment variables, junctions, or application-specific redirection separately. A RAM disk without a persistence/synchronization policy is volatile: its contents disappear when it is removed or the system restarts.

## Driver dependency and release layout

The repository includes a **Windows 10 x64 runtime driver package** and the required user-mode AIM dependencies under `files/`. The installer cabinet is intentionally restricted to Windows 10 x64; the former Windows 7, 8, and 8.1 cabinet entries were removed because those driver packages are not present in this repository.

The supplied package includes:

- `files/aimapi.dll`, `files/aim_ll.exe`, and `files/aim_cli.exe`.
- `files/driver/Win10/phdskmnt.inf` and `phdskmnt.cat`.
- `files/driver/Win10/x64/` with `phdskmnt.sys`, `aimwrfltr.sys`, `awealloc.sys`, `deviodrv.sys`, `deviosvc.exe`, and `VhdAccess.sys`.

The CI checks the catalog signature using the Windows SDK SignTool kernel-mode policy and verifies the package members against that catalog. This validates the package cryptographically on the hosted runner; it does not prove that Windows 10 will load the driver on a target machine, because that also depends on the target OS build, Secure Boot, signing policy, and driver installation state.

The driver source and driver release package are maintained upstream by [ArsenalRecon/Arsenal-Image-Mounter](https://github.com/ArsenalRecon/Arsenal-Image-Mounter). This repository packages the supplied Win10 x64 driver binaries; it does not build or re-sign the kernel driver.

## Release artifacts

The CI packaging script creates:

- `out/release/files.cab` — cabinet payload.
- `out/release/AIMtkYYYYMMDD.zip` — folder containing `install.bat` and `files.cab`.

The ZIP and all seven built executables are uploaded as the `AIM-Toolkit-Windows10-x64` workflow artifact. The hosted CI runner builds and packages files but does not load the driver or perform live RAM-disk resizing. That requires a dedicated Windows 10 x64 test machine with the matching driver installed and the runtime test matrix in `DEVELOPMENT_NOTES_PHASE4_RESIZE.md`.

## Licensing

No new license is asserted here. Preserve the copyright and license notices present in the original files. The original `readme.txt` describes the source files without copyright notices as unrestricted, but that statement should not be applied to third-party driver material or files carrying their own notices.
