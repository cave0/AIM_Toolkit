# AIM Toolkit configuration CLI

aimtk-cli.exe is a first-party Windows x64 console utility for inspecting live RAM-disk telemetry and managing AIM Toolkit configuration. Configuration commands edit only HKLM\SOFTWARE\AIM-tk; the live status command is read-only and does not mount, unmount, resize, or otherwise operate on disks.

## Commands

    aimtk-cli list
    aimtk-cli status R:
    aimtk-cli status R: --json
    aimtk-cli status --all
    aimtk-cli status --all --jsonl
    aimtk-cli export <file.json>
    aimtk-cli validate <file.json>
    aimtk-cli import <file.json>

list shows the global defaults and configured profile slots. status reads the live telemetry mapping for the exact mount-point string used by RamDyn (for a drive-letter disk, use `R:`; for a folder mount, pass its configured path). It reports disk capacity, allocated backing, system memory, session I/O, reclaim counters, allocation method, sample age, and persistent lifetime statistics when available. The optional `--json` switch emits one JSON object for scripts (UTF-8 when stdout is redirected); unavailable lifetime values and undefined percentages are `null`. Status is read-only and does not require configuration writes. `status --all` enumerates configured profiles from HKLM and queries each profile's telemetry mapping; drive-letter profile slots become `R:`-style mount strings, while folder profiles use their stored `RDMountPoint`. Configured profiles are emitted even when their telemetry mapping is absent. Add `--jsonl` to emit one compact JSON object per line with `profileSlot`, `telemetryAvailable`, and, when unavailable, `windowsError`; the output is JSON Lines rather than a single JSON array. This covers configured profiles only, not arbitrary unconfigured disks. export writes UTF-8 JSON. validate parses and validates an import without touching the registry. import requires an elevated terminal.

## JSON schema

The format identifier is AIMToolkitConfig, version 1. It contains a defaults object and a profiles array. The example file at examples/aimtk-config.example.json demonstrates a drive-letter profile and a folder-mount profile.

Each setting uses its actual AIM registry field name. DWORD values are JSON unsigned 32-bit integers, except WantedDrive, which is a single uppercase drive-letter string. String values remain JSON strings. FileSystem is the packed FS_DATA DWORD: low byte selects NTFS (0), FAT (1), FAT32 (2), or exFAT (3); the next byte is 1 for NTFS compression. For example, 256 is NTFS with compression enabled.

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

The source-contract checks cover the command surface, read-only telemetry access and seqlock validation, JSON status fields, field whitelist, merge/rollback behavior, and build/package registration. A successful CI build validates compilation and packaging, not live registry behavior on a target Windows installation.
