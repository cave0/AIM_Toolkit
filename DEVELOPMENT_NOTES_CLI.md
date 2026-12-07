# AIM Toolkit configuration CLI

aimtk-cli.exe is a first-party Windows x64 console utility for inspecting live RAM-disk telemetry and synchronization outcomes, and for managing AIM Toolkit configuration. Configuration commands edit only HKLM\SOFTWARE\AIM-tk; both status commands are read-only and do not mount, unmount, resize, or otherwise operate on disks.

## Commands

    aimtk-cli list
    aimtk-cli status R:
    aimtk-cli status R: --json
    aimtk-cli status --all
    aimtk-cli status --all --jsonl
    aimtk-cli watch R:
    aimtk-cli watch R: --interval-ms 250 --jsonl
    aimtk-cli export <file.json>
    aimtk-cli validate <file.json>
    aimtk-cli validate <file.json> --json
    aimtk-cli import <file.json>

list shows the global defaults and configured profile slots. status reads the live telemetry mapping for the exact mount-point string used by RamDyn (for a drive-letter disk, use `R:`; for a folder mount, pass its configured path). It reports disk capacity, allocated backing, system memory, session I/O, reclaim counters, allocation method, sample age, and persistent lifetime statistics when available. The optional `--json` switch emits one JSON object for scripts (UTF-8 when stdout is redirected); unavailable lifetime values and undefined percentages are `null`. Status is read-only and does not require configuration writes.

`status --all` enumerates configured profiles from HKLM and queries each profile's telemetry mapping; drive-letter profile slots become `R:`-style mount strings, while folder profiles use their stored `RDMountPoint`. Configured profiles are emitted even when their telemetry mapping is absent. The command also reads each profile's saved synchronization result from the registry and includes it in the human-readable output and as a nested `synchronization` object in JSON Lines. It reports availability, status (`running`, `successful`, `failed`, or `unknown`), the interruption marker, last Win32 error, error count, last-attempt and last-success UTC timestamps, last-run duration, files/bytes copied, and entries deleted. Counters describe the most recently recorded run, not lifetime totals.

The service stores status under unprefixed `Sync...` value names for the drive letter in the global `WantedDrive` setting; other drive-letter and folder-mount profiles use `<slot>_Sync...` values. No recorded status is represented by `available: false` with `windowsError: null`; a registry read/type/size problem is reported with its Windows error code. Timestamp strings use ISO 8601 UTC. The service brackets each group of status writes with an odd/even DWORD `SyncGeneration` marker. The CLI reads the marker before and after the fields, retries up to eight times if it is odd or changes, and exposes `snapshotConsistent` plus the verified `generation` in each JSON synchronization object. A legacy profile with no generation marker remains readable but is explicitly reported as unverified (`snapshotConsistent: false`). If the marker stays odd, changes repeatedly, or the new-format fields are incomplete, the synchronization record is unavailable with a Windows error rather than a mixed snapshot. Add `--jsonl` to emit one compact JSON object per configured profile, including `profileSlot`, `telemetryAvailable`, and the synchronization object; the output is JSON Lines rather than a single JSON array. This covers configured profiles only, not arbitrary unconfigured disks. `watch <mount-point>` samples live telemetry immediately and then at the requested interval until Ctrl+C or Ctrl+Break. The default interval is 1000 ms; `--interval-ms` accepts decimal values from 250 through 60000 ms and controls the target start-to-start polling period. Human-readable mode prints each sample consecutively. Add `--jsonl` to emit one compact JSON object per sample, with `observedAtUtc` and the normal status fields. If telemetry becomes unavailable during the watch, JSONL emits a record with `telemetryAvailable: false` and `windowsError`; polling continues so recovery appears as a subsequent live record. The watch command is read-only and does not touch profile configuration or synchronization registry values. export writes UTF-8 JSON to a uniquely named temporary file in the destination directory, flushes it, then installs it; a failed write does not truncate the previous export. Existing files are replaced with `ReplaceFileW`, while new files are installed with a write-through rename. validate parses and validates an import without touching the registry. Its optional --json switch writes one UTF-8 JSON object to stdout: successful results include valid, defaultSettings, and profiles; failed results contain valid:false, with detailed parser diagnostics retained on stderr. The default mode keeps the human-readable success summary. import requires an elevated terminal.

## JSON schema

The format identifier is AIMToolkitConfig, version 1. It contains a defaults object and a profiles array. The example file at examples/aimtk-config.example.json demonstrates a drive-letter profile and a folder-mount profile.

Each setting uses its actual AIM registry field name. DWORD values are JSON unsigned 32-bit integers, except WantedDrive, which is a single uppercase drive-letter string. String values remain JSON strings. FileSystem is the packed FS_DATA DWORD: low byte selects NTFS (0), FAT (1), FAT32 (2), or exFAT (3); the next byte is 1 for NTFS compression. For example, 256 is NTFS with compression enabled. `SyncFlags` is a bitmask and accepts only its currently assigned low five bits (0x00–0x1F); unknown bits are rejected.

Profile slots mirror the existing registry layout:
- A–Z are drive-letter profile prefixes such as R_DriveSize.
- 0–9 are folder-mount profile prefixes such as 0_RDMountPoint.

Only the recognized UI configuration settings are exported/imported. Per-profile-only fields are restricted to those the existing UI actually stores per profile. Synchronization status, last-success timestamps, lifetime telemetry, and unrelated values are excluded.

## Import behavior and safeguards

Import is a merge, not a reset. Supplied values overwrite matching defaults/profile values. Omitted values and profiles remain unchanged; the CLI does not delete old profiles. It validates the full document, recognized field names, types, string-length limits, numeric ranges, and duplicate fields/slots before attempting registry writes.

Before writing, it snapshots the prior values for all target names. If a registry write fails, it attempts to restore each value already written, or delete it again if it did not previously exist. A rollback failure is reported explicitly; inspect the named registry key before relying on the configuration. This is best-effort rollback, not a kernel transaction.

The JSON can change auto-start settings and the RunObject command that AIM launches after mounting. Import only files from sources you trust, and review these values before import. The import command itself does not execute RunObject or start any disk.

A successful import can change the profile settings used on the next GUI/service configuration cycle. It does not immediately restart services or remount active disks. Keep an exported backup before applying changes to a machine in production.

## Build and validation

The CLI is built as a console x64 PE executable by AIMtk-cli/comp.bat. It is included in comp_all.bat, the Windows CI build artifact, the installer CAB, and the normal installer file list.

The source-contract checks cover the command surface, read-only telemetry access and seqlock validation, JSON status fields, field whitelist, merge/rollback behavior, and build/package registration. On the Windows CI runner, `scripts/test-cli-config.ps1` executes the built CLI's `validate` command against real temporary files. It covers UTF-8/BOM handling, literal and escaped supplementary Unicode, malformed/duplicate JSON properties, schema and version failures, numeric field boundaries and invalid selector values, each supported file-system code/compression combination, NUMA sentinel values, string-length boundaries, duplicate profile slots, invalid UTF-8, and parser size/depth/token limits. Its JSON-mode cases assert one non-empty stdout line, the exact success/failure property sets, correct default and profile counts (including a profile-only document), clean stderr on success, and a field-specific failure diagnostic on stderr. The harness runs only `validate`; it never imports configuration or modifies the registry. A successful CI run validates the parser in the compiled Windows executable, but not live registry import/rollback or service behavior on a target installation.


## Startup-created RAM-disk folders

The `TempFolder` DWORD controls whether startup folders are created on in-memory RAM disks. The `AutoFolders` REG_SZ value stores one relative path per line. It is profile-aware: drive and folder profiles use their prefixed `<slot>_AutoFolders` value, with the global `AutoFolders` value as fallback. Older profiles without either value use the built-in default list. The RamDisk Configuration Tool exposes the list through **Configure folders...**. The list can be empty to create no directories; the separate checkbox controls whether creation is enabled.

The default list contains `Temp\\User`, `Temp\\System`, the Edge cache, Thinstall, CrashDumps, DjVuImager, Lege temporary, EBWebView Crashpad, GBE backup/output, and Icecream Ebook Reader Bookshelf/Import directories. Paths are relative to the RAM-disk root, one per line, and are limited to 8191 total characters and fewer than 260 characters per path. Rooted paths, drive prefixes, traversal components, reserved DOS device names, invalid Windows path characters, and components ending in a space or dot are rejected. Existing child reparse points are never followed. CLI import/export supports `AutoFolders` as a string field and applies the same path validation.

Stored `AutoFolders` registry strings are accepted by the UI/startup path only when the value is `REG_SZ`, its reported byte length is valid and within the configured buffer, its final WCHAR is the sole NUL terminator, and the contained path list passes the same relative-path validator. A malformed per-profile value falls back to the global value; a malformed or missing global value falls back to the built-in defaults. This prevents a truncated or embedded-NUL registry string from reusing stale characters from a previous profile.
