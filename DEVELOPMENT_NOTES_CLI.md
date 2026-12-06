# AIM Toolkit configuration CLI

aimtk-cli.exe is a first-party Windows x64 console utility for inspecting, exporting, validating, and importing AIM Toolkit configuration. It edits only HKLM\SOFTWARE\AIM-tk; it does not mount, unmount, resize, or otherwise operate on disks.

## Commands

    aimtk-cli list
    aimtk-cli export <file.json>
    aimtk-cli validate <file.json>
    aimtk-cli import <file.json>

list shows the global defaults and configured profile slots. export writes UTF-8 JSON. validate parses and validates an import without touching the registry. import requires an elevated terminal.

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

The source-contract checks cover the command surface, field whitelist, merge/rollback behavior, and build/package registration. A successful CI build validates compilation and packaging, not live registry behavior on a target Windows installation.
