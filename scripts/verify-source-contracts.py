#!/usr/bin/env python3
"""Build-independent source-contract checks for AIM Toolkit Phase 4."""
from pathlib import Path
import ctypes
import json
import re
import sys

ROOT = Path(__file__).resolve().parents[1]


def read(relative: str) -> str:
    path = ROOT / relative
    if not path.is_file():
        raise AssertionError(f"required source file is missing: {relative}")
    return path.read_text(encoding="utf-8", errors="strict")


def require(text: str, pattern: str, description: str) -> None:
    if re.search(pattern, text, re.MULTILINE) is None:
        raise AssertionError(f"missing source contract: {description}")


def main() -> int:
    telemetry = read("inc/telemetry.h")
    ramdyn = read("RamDyn/RamDyn.c")
    service = read("AIMtk-svc/AIMtk-svc.c")
    ui = read("RamDiskUI/RamDiskUI.c")
    ui_resources = read("RamDiskUI/resource.rc")
    manifest = read("RamDiskUI/manifest")
    notes = read("DEVELOPMENT_NOTES_PHASE4_RESIZE.md")
    sync_notes = read("DEVELOPMENT_NOTES_PERSISTENCE.md")
    secure_zero_notes = read("DEVELOPMENT_NOTES_SECURE_ZERO.md")
    memory_gauge_notes = read("DEVELOPMENT_NOTES_MEMORY_GAUGE.md")
    cli = read("AIMtk-cli/aimtk-cli.c")
    cli_build = read("AIMtk-cli/comp.bat")
    root_build = read("comp_all.bat")
    windows_build = read("scripts/build-windows.ps1")
    cli_runtime_tests = read("scripts/test-cli-config.ps1")
    workflow = read(".github/workflows/windows-ci.yml")
    package = read("scripts/package-windows.ps1")
    release_zip_verifier = read("scripts/verify-release-zip.ps1")
    release_zip_tests = read("scripts/test-release-zip.ps1")
    cab_member_verifier = read("scripts/verify-cab-members.ps1")
    cab_member_tests = read("scripts/test-cab-members.ps1")
    cab = read("cab.txt")
    installer = read("install/config.c")
    cli_notes = read("DEVELOPMENT_NOTES_CLI.md")
    cli_example_text = read("examples/aimtk-config.example.json")
    try:
        cli_example = json.loads(cli_example_text)
    except json.JSONDecodeError as exc:
        raise AssertionError(f"CLI example is not valid JSON: {exc}") from exc


    # Service-side registry settings must match the CLI schema and never reuse stale bytes.
    require(service, r"static LONG read_profile_dword\(HKEY key, LPCWSTR value_name, DWORD \*value_out\)[\s\S]*?type != REG_DWORD \|\| size != sizeof candidate",
        "service accepts required numeric settings only as exact REG_DWORD values")
    require(service, r"static LONG read_optional_profile_dword\(HKEY key, LPCWSTR value_name,[\s\S]*?read_profile_dword\(key, value_name, &candidate\)[\s\S]*?result == ERROR_FILE_NOT_FOUND",
        "service defaults only absent optional DWORD settings")
    require(service, r"static LONG read_profile_qword\(HKEY key, LPCWSTR value_name, ULONGLONG \*value_out\)[\s\S]*?type != REG_QWORD \|\| size != sizeof candidate",
        "service accepts synchronization timestamps only as exact REG_QWORD values")
    require(service, r"static LONG read_optional_profile_qword\(HKEY key, LPCWSTR value_name,[\s\S]*?read_profile_qword\(key, value_name, &candidate\)[\s\S]*?result == ERROR_FILE_NOT_FOUND",
        "service defaults only an absent optional QWORD timestamp")
    require(service, r'read_optional_profile_dword\(reg_key, key_ptr, 0, &flags\);[\s\S]*?if \(flags & ~0x1FUL\)',
        "service validates the SyncFlags type, size, and assigned-bit mask")
    require(service, r'read_optional_profile_dword\(reg_key, key_ptr, 0, &sync_interval\);[\s\S]*?sync_interval != 0 && sync_interval != 5 && sync_interval != 15 &&[\s\S]*?sync_interval != 30 && sync_interval != 60',
        "service validates the SyncInterval type, size, and supported values")
    require(service, r'lstrcpyW\(&key_name\[2\], L"SyncLastSuccess"\);[\s\S]*?read_optional_profile_qword\(reg_key, key_ptr, 0, &last_success\);[\s\S]*?if \(value_result != ERROR_SUCCESS\)[\s\S]*?continue;[\s\S]*?if \(last_success && now_value_local >= last_success',
        "periodic scheduling validates SyncLastSuccess before calculating the next due time")
    if re.search(r'RegQueryValueExW\(reg_key, key_ptr, NULL, NULL, \(BYTE\*\)&last_success', service):
        raise AssertionError("service must not read SyncLastSuccess without registry type/size validation")
    if re.search(r"RegQueryValueExW\(reg_key, key_ptr, NULL, NULL, \(BYTE\*\)&(?:flags|sync_interval)", service):
        raise AssertionError("service must not read SyncFlags or SyncInterval without registry type/size validation")

    require(service, r"static LONG read_wanted_drive\(HKEY key, DWORD \*wanted_drive_out\)[\s\S]*?read_optional_profile_dword\(key, L\"WantedDrive\", 'R',[ \t]*&wanted_drive\)[\s\S]*?wanted_drive < 'A' \|\| wanted_drive > 'Z'",
        "service defaults only a missing WantedDrive and rejects invalid drive selectors")
    require(service, r'value_result = read_wanted_drive\(reg_key, &wanted_drive\);[\s\S]*?RegCloseKey\(reg_key\);[\s\S]*?goto stop;',
        "service validates WantedDrive before selecting profile registry slots")
    require(service, r'lstrcpyW\(&key_name\[2\], L\"VolumeID\"\);[\s\S]*?read_profile_dword\(reg_key, key_ptr, &reg_volume_id\);[\s\S]*?goto disk_finished;',
        "service requires an exact REG_DWORD VolumeID before volume identity comparison")
    require(service, r'read_profile_dword\(key, key_ptr, &status_value\);[\s\S]*?status_value == SYNC_STATUS_RUNNING',
        "interrupted-sync recovery validates stored status as an exact DWORD")
    require(service, r'lstrcpyW\(&key_name\[2\], L"SyncStatus"\);[\s\S]*?read_optional_profile_dword\(reg_key, key_ptr, 0, &stored_status\);',
        "active synchronization validates the previous status DWORD before using it")
    if re.search(r'RegQueryValueExW\(reg_key, L"WantedDrive", NULL, NULL', service):
        raise AssertionError("service must not read WantedDrive without registry type/size validation")
    if re.search(r'RegQueryValueExW\(reg_key, key_ptr, NULL, NULL, \(BYTE\*\)&reg_volume_id', service):
        raise AssertionError("service must not read VolumeID without registry type/size validation")
    if re.search(r'RegQueryValueExW\(reg_key, key_ptr, NULL, NULL, \(BYTE\*\)&stored_status', service):
        raise AssertionError("service must not read SyncStatus without registry type/size validation")

    require(service, r"static LONG read_profile_reg_sz\(HKEY key, LPCWSTR value_name,[\s\S]*?type != REG_SZ \|\| bytes < sizeof\(WCHAR\) \|\|[\s\S]*?bytes % sizeof\(WCHAR\)[\s\S]*?value_out\[chars - 1\] != 0 \|\| lstrlenW\(value_out\) != chars - 1",
        "service accepts only bounded, terminated REG_SZ strings without embedded NULs")
    require(service, r'if \(mode == SYNC_MODE_MANUAL && !flags && !sync_interval\) continue;[\s\S]*?read_profile_reg_sz\(reg_key, key_ptr, image_file',
        "service keeps manual synchronization limited to explicitly enabled profiles")
    require(service, r'read_profile_reg_sz\(reg_key, key_ptr, image_file, _countof\(image_file\)\);[\s\S]*?value_result == ERROR_FILE_NOT_FOUND',
        "service validates ImageFile before using it as a synchronization destination")
    require(service, r'read_profile_reg_sz\(reg_key, key_name, mount_point, _countof\(mount_point\)\);[\s\S]*?if \(!mount_point\[0\]\)',
        "service validates numbered-profile RDMountPoint before querying the source volume")
    if re.search(r"RegQueryValueExW\(reg_key, (?:key_ptr|key_name), NULL, NULL, \(BYTE\*\)(?:image_file|mount_point)", service):
        raise AssertionError("service must not read ImageFile or RDMountPoint without REG_SZ validation")

    require(telemetry, r"#define\s+AIMTK_TELEMETRY_VERSION\s+4UL", "telemetry ABI version 4")
    for field in ("resize_status", "resize_request_bytes", "resize_error", "resize_supported",
                  "lifetime_read_bytes", "lifetime_write_bytes", "lifetime_peak_allocated_bytes",
                  "lifetime_max_read_bytes_per_sec", "lifetime_max_write_bytes_per_sec",
                  "lifetime_stats_available"):
        require(telemetry, rf"\b{field}\b", f"shared resize field {field}")

    for status in ("IDLE", "PENDING", "IN_PROGRESS", "SUCCEEDED", "PARTIAL", "FAILED"):
        require(telemetry, rf"AIMTK_RESIZE_STATUS_{status}\s+\d+L", f"resize status {status}")

    for symbol, description in (
        ("ImScsiExtendDevice", "driver LUN extension"),
        ("IOCTL_DISK_GROW_PARTITION", "partition growth IOCTL"),
        ("FSCTL_EXTEND_VOLUME", "NTFS volume extension"),
        ("metadata_lock", "allocation metadata synchronization"),
        ("cleanup_lock", "background cleanup/resize synchronization"),
        ("AIMTK_RESIZE_STATUS_PARTIAL", "partial-failure reporting"),
    ):
        require(ramdyn, rf"\b{re.escape(symbol)}\b", description)

    # First-party CLI: allowlisted configuration only, strict JSON validation,
    # non-destructive merge, and best-effort rollback if a registry write fails.
    require(cli, r"int wmain\(int argc, WCHAR \*\*argv\)", "Unicode console CLI entry point")
    for command in ("list", "export", "validate", "import"):
        require(cli, rf'L"{command}"', f"CLI supports {command}")
    require(cli, r"validate <file\.json> \[--json\]", "CLI documents machine-readable validation syntax")
    require(cli, r"static BOOL validate_config_file", "CLI has a dedicated configuration validation entry point")
    require(cli, r'\\"valid\\"', "CLI JSON validation emits a machine-readable validity field")
    require(cli, r'#define AIMTK_REG_PATH L"SOFTWARE\\\\AIM-tk"', "CLI targets only the AIM configuration registry key")
    require(cli, r"static const FIELD_DEF g_fields\[\]", "CLI uses a fixed registry-field allowlist")
    require(cli, r"#define MAX_JSON_BYTES \(1024UL \* 1024UL\)", "CLI bounds JSON input size")
    require(cli, r"#define MAX_JSON_DEPTH 64", "CLI bounds JSON nesting depth")
    require(cli, r"!profile->count", "CLI rejects empty profile entries")
    require(cli, r'JSON_FORMAT L"AIMToolkitConfig"', "CLI identifies a versioned JSON format")
    require(cli, r"object_has_only", "CLI rejects unrecognized schema properties")
    require(cli, r"Duplicate profile slot", "CLI rejects duplicate profile slots")
    require(cli, r"validate_number", "CLI validates numeric field ranges")
    require(cli, r'if \(!_wcsicmp\(name, L"SyncFlags"\)\) return \(value & ~0x1FUL\) == 0;', "CLI rejects unassigned synchronization flag bits")
    require(cli, r"profile_field_allowed", "CLI limits per-profile settings to fields used by the UI")
    require(cli, r"return value <= 2;", "CLI validates three-way allocation selectors")
    require(cli, r"value >= 12 && value <= 30", "CLI enforces supported allocation block-size range")
    require(cli, r"if \(!_wcsicmp\(name, L\"WantedDrive\"\)\) \{", "CLI treats drive-letter default as a string in JSON")
    require(cli, r"CONFIG \*config = \(CONFIG\*\)calloc\(1, sizeof\(CONFIG\)\)", "large configuration snapshots are heap allocated")
    require(cli, r"RegFlushKey\(key\)", "CLI flushes imported registry values")
    require(workflow, r"test-cli-config\.ps1 -CliPath ./out/windows-x64/aimtk-cli\.exe",
        "Windows CI executes the built CLI configuration validator")
    require(cli_runtime_tests, r"& \$resolvedCli validate \$casePath",
        "CLI runtime tests invoke the built validator executable")
    require(cli_runtime_tests, r"JSON validation success", "CLI runtime tests validate successful JSON output")
    require(cli_runtime_tests, r"JSON validation profile-only success", "CLI runtime tests validate profile-only JSON counts")
    require(cli_runtime_tests, r"JSON validation failure", "CLI runtime tests validate failed JSON output")
    require(cli_runtime_tests, r"\$stdoutLines\.Count\s*-ne\s*1", "CLI JSON validation emits exactly one stdout line")
    require(cli_runtime_tests, r"\$expectedProperties = @\('defaultSettings', 'profiles', 'valid'\)", "CLI JSON validation enforces the exact success property set")
    require(cli_runtime_tests, r"\$expectedProperties = @\('valid'\)", "CLI JSON validation enforces the exact failure property set")
    require(cli_runtime_tests, r"\$stderrText -notlike", "CLI JSON validation preserves failure diagnostics on stderr")
    require(cli_runtime_tests, r"\$global:LASTEXITCODE = 0",
        "CLI runtime tests do not leak expected negative-case exit codes to PowerShell")
    if re.search(r"& \$resolvedCli import", cli_runtime_tests):
        raise AssertionError("CLI parser smoke tests must not import or modify registry settings")
    for case in ("malformed JSON", "duplicate setting property", "unknown root property",
                 "unsupported format version", "numeric range violation", "uint32 overflow",
                 "wrong setting type", "all numeric lower boundaries", "all numeric upper boundaries",
                 "escaped Unicode surrogate pair",
                 "SyncFlags empty mask", "SyncFlags all assigned bits",
                 "maximum Label length", "Label over limit", "maximum SyncExcluded length",
                 "SyncExcluded over limit", "maximum RDMountPoint length", "RDMountPoint over limit",
                 "maximum ImageFile length", "ImageFile over limit",
                 "maximum RunObject length", "RunObject over limit",
                 "invalid Unit=3", "invalid Cluster=9", "invalid BlockSize=11", "invalid BlockSize=31",
                 "invalid DynMethod=3", "invalid Awealloc=3", "invalid Dynamic=2",
                 "invalid FileSystem=4", "invalid FileSystem=512", "invalid SectorSize=1024",
                 "invalid NumaNode=65536", "invalid SyncFlags unknown bit", "invalid SyncFlags high bits", "invalid SyncInterval=10",
                 "fractional setting value rejected", "boolean setting value rejected",
                 "leading zero integer rejected", "negative integer rejected",
                 "WantedDrive lowercase rejected", "duplicate profile slot", "invalid UTF-8 bytes",
                 "JSON nesting limit", "JSON token limit", "one-megabyte input limit"):
        require(cli_runtime_tests, rf"(?:-Name\s+|Name\s*=\s*)'{re.escape(case)}'", f"CLI runtime test covers {case}")
    require(cli_runtime_tests, r'file-system value \{0\}', "CLI runtime tests all file-system/compression combinations")
    require(cli_runtime_tests, r'NUMA sentinel \{0\}', "CLI runtime tests the two NUMA sentinel encodings")
    require(cli_runtime_tests, r'sync interval \{0\}', "CLI runtime tests every supported sync interval")
    export_writer = re.search(r"static BOOL write_utf8_file\(.*?\n\}", cli, re.DOTALL)
    if export_writer is None:
        raise AssertionError("CLI atomic export writer not found")
    require(export_writer.group(0), r"CreateFileW\(temporary_path,[\s\S]*?CREATE_NEW",
        "CLI creates a new temporary export without truncating the destination")
    require(export_writer.group(0), r"FlushFileBuffers\(file\)",
        "CLI flushes the complete temporary export before installation")
    require(export_writer.group(0), r"install_export_file\(temporary_path,\s*path",
        "CLI installs the export only after the temporary file is complete")
    if export_writer.group(0).index("FlushFileBuffers(file)") > export_writer.group(0).index("install_export_file("):
        raise AssertionError("CLI must flush the temporary export before installing it")
    require(export_writer.group(0), r"DeleteFileW\(temporary_path\)",
        "CLI removes abandoned temporary exports")
    if re.search(r"CreateFileW\(path,[\s\S]*?CREATE_ALWAYS", export_writer.group(0)):
        raise AssertionError("CLI export must not truncate the destination before a complete replacement is ready")
    require(cli, r"ReplaceFileW\(path,\s*temporary_path,\s*NULL,\s*0",
        "CLI atomically replaces an existing export while retaining its security descriptor")
    require(cli, r"MoveFileExW\(temporary_path,\s*path,\s*MOVEFILE_WRITE_THROUGH\)",
        "CLI installs a new export with write-through rename")
    require(cli, r"if \(!last_separator && path\[0\] && path\[1\] == L':'\)",
        "CLI keeps drive-relative export temporary files on the target drive")
    if "CreateProcess" in cli or "ShellExecute" in cli:
        raise AssertionError("CLI must not execute configured RunObject commands or launch processes")
    if cli_example.get("format") != "AIMToolkitConfig" or cli_example.get("version") != 1:
        raise AssertionError("CLI example does not use the supported format/version")
    example_slots = [profile.get("slot") for profile in cli_example.get("profiles", [])]
    if len(example_slots) != len(set(example_slots)) or any(
        not isinstance(slot, str) or len(slot) != 1 or
        not (("A" <= slot <= "Z") or ("0" <= slot <= "9"))
        for slot in example_slots
    ):
        raise AssertionError("CLI example profile slots are invalid or duplicated")
    installer_files = re.search(r"static WCHAR \*file_list\[\] = \{([^}]*)\};", installer)
    if installer_files is None:
        raise AssertionError("installer file list declaration not found")
    installer_members = installer_files.group(1)
    cli_index = installer_members.find('L"aimtk-cli.exe"')
    config_index = installer_members.find('L"config.exe"')
    if cli_index < 0 or config_index < 0 or cli_index >= config_index:
        raise AssertionError("aimtk-cli.exe must precede config.exe so uninstall does not delete the running installer")

    require(cli, r"RegQueryValueExW", "CLI snapshots existing registry values before import")
    require(cli, r"old_size > MAX_STRING_CHARS \* sizeof\(WCHAR\)", "CLI bounds memory use when backing up existing registry values")
    require(cli, r"rolling back earlier writes", "CLI attempts rollback when a registry write fails")
    require(cli, r"RegDeleteValueW", "CLI rollback removes values that did not previously exist")
    require(cli, r"Unspecified settings and profiles are retained", "CLI import is a non-destructive merge")
    require(cli, r'#include "..\\inc\\telemetry.h"', "CLI shares the telemetry ABI header")
    live_reader = re.search(r"static BOOL read_live_telemetry\(.*?\n\}", cli, re.DOTALL)
    if live_reader is None:
        raise AssertionError("CLI live telemetry reader not found")
    require(live_reader.group(0), r"OpenFileMappingW\(FILE_MAP_READ,\s*FALSE,\s*mapping_name\)", "CLI opens telemetry mappings read-only")
    require(live_reader.group(0), r"CopyMemory\(snapshot,\s*\(const void\*\)view,\s*sizeof\(\*snapshot\)\)", "CLI copies the full telemetry snapshot")
    require(live_reader.group(0), r"before\s*!=\s*after\s*\|\|\s*\(after\s*&\s*1\)", "CLI verifies a stable seqlock snapshot")
    require(live_reader.group(0), r"snapshot->version\s*!=\s*AIMTK_TELEMETRY_VERSION", "CLI rejects incompatible telemetry versions")
    if "FILE_MAP_WRITE" in live_reader.group(0) or "Interlocked" in live_reader.group(0):
        raise AssertionError("CLI telemetry status reader must not write to shared state")
    require(cli, r'_wcsicmp\(argv\[1\],\s*L"status"\)', "CLI exposes a status command")
    require(cli, r"status <mount-point> \[--json\]", "CLI documents the status command syntax")
    require(cli, r"if \(argc < 3\) \{ usage\(\); return 2; \}", "CLI validates status arguments before dereferencing argv[2]")
    require(cli, r"status --all \[--jsonl\]", "CLI documents all-profile status and JSON Lines syntax")

    require(cli, r"watch <mount-point>", "CLI exposes streaming telemetry watch")
    require(cli, r"#define WATCH_DEFAULT_INTERVAL_MS 1000UL", "CLI watch defaults to one second")
    require(cli, r"#define WATCH_MIN_INTERVAL_MS 250UL", "CLI watch enforces minimum interval")
    require(cli, r"#define WATCH_MAX_INTERVAL_MS 60000UL", "CLI watch enforces maximum interval")
    require(cli, r"static BOOL parse_watch_interval", "CLI validates watch interval input")
    require(cli, r"cursor;[\s\S]*?cursor < L'0'[\s\S]*?cursor > L'9'", "CLI watch accepts decimal interval digits only")
    require(cli, r"CTRL_C_EVENT", "CLI watch handles Ctrl+C")
    require(cli, r"CTRL_BREAK_EVENT", "CLI watch handles Ctrl+Break")
    require(cli, r"SetConsoleCtrlHandler", "CLI watch registers a console handler")
    require(cli, r"InterlockedExchange\(&g_watch_stop_requested, 1\)", "CLI watch requests atomic stop")
    require(cli, r"GetTickCount64\(\) \+ interval_ms", "CLI watch uses start-to-start interval timing")
    require(cli, r"observedAtUtc", "CLI watch JSON includes observation timestamp")
    require(cli, r"print_watch_error_json", "CLI watch emits telemetry-unavailable JSON records")
    require(cli, r"TRUE, 0, NULL, observed_at_utc", "CLI watch reuses compact live telemetry JSON output")
    require(cli, r"wbuf_compact_json\(&output\)", "CLI watch error records are compact JSON")
    profile_mount = re.search(r"static BOOL profile_mount_point\(.*?\n\}", cli, re.DOTALL)
    if profile_mount is None:
        raise AssertionError("CLI profile mount-point resolver not found")
    require(profile_mount.group(0), r"mount_point\[0\]\s*=\s*profile->slot", "drive-letter slots map to mount-point strings")
    require(profile_mount.group(0), r"mount_point\[1\]\s*=\s*L':'", "drive-letter slots map with a colon")
    require(profile_mount.group(0), r"RDMountPoint", "folder profiles use their configured mount point")
    status_all = re.search(r"static BOOL status_all_command\(.*?\n\}", cli, re.DOTALL)
    if status_all is None:
        raise AssertionError("CLI all-profile status command not found")
    require(status_all.group(0), r"load_registry_config", "all-profile status enumerates configured profiles")
    require(status_all.group(0), r"print_unavailable_status_json", "JSON Lines includes configured profiles without live telemetry")
    require(cli, r'\\"telemetryAvailable\\"', "CLI status JSON distinguishes live and unavailable mappings")
    require(cli, r'\\"profileSlot\\"', "all-profile JSON Lines identifies the registry profile slot")
    compact_json = re.search(r"static void wbuf_compact_json\(.*?\n\}", cli, re.DOTALL)
    if compact_json is None:
        raise AssertionError("compact JSON writer not found")
    require(compact_json.group(0), r"in_string", "JSON compaction preserves whitespace inside strings")
    require(compact_json.group(0), r"escaped", "JSON compaction handles escaped quotes and backslashes")
    require(cli, r"wbuf_compact_json\(&output\)[\s\S]*?wbuf_char\(&output,\s*L'\\n'\)", "each JSON Lines status record is newline terminated")
    json_writer = re.search(r"static BOOL write_status_json_stdout\(LPCWSTR text\)\s*\{.*?\n\}", cli, re.DOTALL)
    if json_writer is None:
        raise AssertionError("CLI UTF-8 status JSON writer not found")
    require(json_writer.group(0), r"WriteConsoleW", "CLI writes Unicode correctly to a console")
    require(json_writer.group(0), r"WideCharToMultiByte\(CP_UTF8", "CLI writes UTF-8 when stdout is redirected")
    require(json_writer.group(0), r"WriteFile\(output", "CLI writes redirected JSON bytes to stdout")
    for field in ("backingUtilizationPercent", "systemUsedPercent", "sessionReadBytes",
                  "sessionWriteBytes", "allocationFailures", "lifetimeStatsAvailable"):
        require(cli, rf'\\"{field}\\"', f"CLI JSON status includes {field}")
    require(cli_notes, r"Status is read-only", "CLI documentation states status is read-only")

    # The synchronization service stores either unprefixed values for WantedDrive
    # or <slot>_prefixed values for all other drive/folder profiles. The CLI must
    # mirror that mapping and query the registry without changing service state.
    sync_writer = re.search(r"static void make_disk_value_name\(.*?\n\}", service, re.DOTALL)
    if sync_writer is None:
        raise AssertionError("service synchronization registry value-name helper not found")
    require(sync_writer.group(0), r"disk_key == wanted_drive", "service uses unprefixed synchronization values for WantedDrive")
    require(sync_writer.group(0), r"value_name\[0\] = disk_key", "service prefixes synchronization values for other profiles")
    require(service, r"static BOOL begin_disk_sync_status_update", "service opens a generation-marked synchronization status update")
    require(service, r"static BOOL end_disk_sync_status_update", "service closes synchronization status generation after all field writes")
    require(service, r"SyncGeneration", "service persists the synchronization status generation marker")
    require(service, r"return RegSetValueExW\(key, value_name", "service propagates registry write results to synchronization status callers")
    require(service, r"write_disk_sync_running_status", "service generation-marks the running state and resets current-run counters")
    require(service, r"recover_disk_sync_status", "service recovers incomplete generation-marked status updates")
    require(service, r"generation_odd", "service recovery detects an interrupted odd generation")

    sync_reader = re.search(r"static BOOL read_sync_status_snapshot\(.*?\n\}", cli, re.DOTALL)
    if sync_reader is None:
        raise AssertionError("CLI synchronization status reader not found")
    sync_reader_source = sync_reader.group(0)
    require(sync_reader_source, r"read_profile_sync_value", "CLI queries each synchronization registry field")
    require(sync_reader_source, r"attempt < 8", "CLI bounds retries for unstable synchronization snapshots")
    require(sync_reader_source, r"generation_before & 1", "CLI rejects in-progress odd synchronization generations")
    require(sync_reader_source, r"generation_before != generation_after", "CLI verifies the generation did not change during its read")
    require(sync_reader_source, r"snapshot->snapshot_consistent = TRUE", "CLI marks verified generation snapshots consistent")
    require(sync_reader_source, r"snapshot->snapshot_consistent = FALSE", "CLI distinguishes legacy or unstable snapshots")
    require(sync_reader_source, r"result == 0 && has_generation", "CLI rejects incomplete new-format status records")
    if re.search(r"RegSetValueExW|RegCreateKeyExW|RegDeleteValueW", sync_reader_source):
        raise AssertionError("CLI synchronization status reader must remain read-only")
    require(cli, r"static BOOL make_sync_registry_value_name", "CLI maps registry status names by profile slot")
    require(cli, r"slot == wanted_drive", "CLI uses the unprefixed status name for the configured drive")
    require(cli, r"KEY_QUERY_VALUE", "CLI opens synchronization status registry data read-only")
    require(cli, r"FileTimeToSystemTime", "CLI formats synchronization FILETIME values as UTC")
    for field in ("SyncStatus", "SyncInterrupted", "SyncLastAttempt", "SyncLastSuccess",
                  "SyncLastDurationMs", "SyncFilesCopied", "SyncBytesCopied",
                  "SyncFilesDeleted", "SyncErrorCount", "SyncLastError"):
        require(cli, rf'L"{field}"', f"CLI reads synchronization field {field}")
    for field in ("available", "snapshotConsistent", "generation", "windowsError", "status", "interrupted", "lastError",
                  "errorCount", "lastAttemptUtc", "lastSuccessUtc", "lastDurationMs",
                  "filesCopied", "bytesCopied", "filesDeleted"):
        require(cli, rf'\\"{field}\\"', f"CLI JSON synchronization object includes {field}")
    status_all = re.search(r"static BOOL status_all_command\(.*?\n\}", cli, re.DOTALL)
    if status_all is None:
        raise AssertionError("CLI all-profile status command not found")
    require(status_all.group(0), r"read_sync_status_snapshot", "all-profile status includes synchronization state")
    require(cli_notes, r"status --all[\s\S]*?synchronization", "CLI documentation describes synchronization status output")
    if "SyncGeneration" not in cli_notes or "snapshotConsistent" not in cli_notes:
        raise AssertionError("CLI documentation omits generation-verified synchronization snapshots")
    if "odd/even `SyncGeneration`" not in sync_notes:
        raise AssertionError("persistence notes omit generation-marked synchronization updates")
    require(cli_build, r"-municode", "CLI is built with Unicode console startup")
    require(cli_build, r"-ladvapi32", "CLI links the Windows registry API")
    require(root_build, r"cd \.\.\\AIMtk-cli[\s\S]*?call comp\.bat -", "local build includes CLI")
    require(windows_build, r"Directory = 'AIMtk-cli'; Executable = 'aimtk-cli\.exe'", "Windows CI builds CLI")
    require(package, r"'aimtk-cli\.exe'", "release packaging includes CLI")
    require(package, r"verify-cab-members\.ps1", "release packaging verifies exact CAB membership")
    require(package, r"verify-release-zip\.ps1", "release packaging verifies the final installer ZIP")
    require(cab_member_verifier, r"missing:", "CAB verifier detects missing members")
    require(cab_member_verifier, r"unexpected:", "CAB verifier rejects unexpected members")
    require(cab_member_verifier, r"duplicate members", "CAB verifier rejects duplicate members")
    require(cab_member_verifier, r"no recognizable CAB members", "CAB verifier rejects unparseable listings")
    require(cab_member_tests, r"Invoke-ValidCase", "CAB member tests include a valid listing")
    require(cab_member_tests, r"Invoke-RejectedCase", "CAB member tests assert invalid listing rejection")
    for case in ("missing member", "unexpected extra member", "duplicate member", "unrecognized listing"):
        require(cab_member_tests, re.escape(case), f"CAB member tests cover {case}")
    require(workflow, r"test-cab-members\.ps1", "Windows CI runs CAB member verifier tests")
    require(release_zip_verifier, r"exactly two files", "installer ZIP rejects missing or extra files")
    require(release_zip_verifier, r"duplicate file", "installer ZIP rejects duplicate entries")
    require(release_zip_verifier, r"SHA256", "installer ZIP entries are checked against source hashes")
    require(release_zip_verifier, r"System\.IO\.Compression\.ZipArchive", "installer ZIP is inspected without extracting files")
    require(release_zip_tests, r"Invoke-ValidCase", "release ZIP tests include a valid archive fixture")
    require(release_zip_tests, r"Invoke-RejectedCase", "release ZIP tests assert invalid archive rejection")
    for case in ("modified installer payload", "missing installer payload", "unexpected extra file",
                 "duplicate file entry", "unexpected release directory", "nested archive path",
                 "backslash archive path"):
        require(release_zip_tests, re.escape(case), f"release ZIP tests cover {case}")
    require(workflow, r"test-release-zip\.ps1", "Windows CI runs release ZIP negative-case tests")
    require(cab, r"files\\aimtk-cli\.exe", "installer CAB contains CLI")
    require(installer, r"aimtk-cli\.exe", "installer installs and removes CLI")
    require(cli_notes, r"Import is a", "CLI merge behavior is documented")
    require(cli_notes, r"RunObject", "CLI import security implications are documented")
    require(cli_example_text, r'"format": "AIMToolkitConfig"', "sample JSON uses the supported schema")
    require(cli_example_text, r'"WantedDrive": "R"', "sample JSON uses a drive-letter default")

    require(ui, r"AIMTK_TELEMETRY_VERSION", "UI checks telemetry ABI version")
    require(ui, r"resize_supported", "UI capability gating")
    require(ui, r"AIMTK_RESIZE_STATUS_PENDING", "UI request status handling")
    require(ramdyn, r"RegCreateKeyExW\(HKEY_LOCAL_MACHINE, L\"SOFTWARE\\\\AIM-tk\\\\Statistics\"", "lifetime metrics are stored in the machine registry")
    require(ramdyn, r"lifetime_stats_save\(read_total, write_total, peak_bytes, max_read_rate, max_write_rate\)", "lifetime metrics are checkpointed")
    require(ramdyn, r"now - last_save_tick >= 60000", "lifetime metrics are checkpointed at a bounded interval")
    require(ui, r"snapshot\.lifetime_stats_available", "UI distinguishes unavailable persistent statistics")
    require(ui, r"ID_MON_MAX_READ", "UI displays maximum lifetime read throughput")
    require(ui, r"ID_MON_MAX_WRITE", "UI displays maximum lifetime write throughput")

    require(ui, r"monitor_update_allocation_gauge\(hDlg,\s*snapshot\.allocated_bytes,\s*snapshot\.disk_size_bytes\)", "allocation gauge uses backing bytes and configured capacity")
    require(ui, r"InvalidateRect\(gauge,\s*NULL,\s*TRUE\)", "allocation gauge redraws after telemetry updates")
    require(ui, r"case WM_DRAWITEM:[\s\S]*?CtlID\s*==\s*ID_MON_GAUGE", "monitor page dispatches owner-draw gauge rendering")
    gauge_draw = re.search(r"static void monitor_draw_allocation_gauge\(const DRAWITEMSTRUCT \*draw\)(.*?)\n\}", ui, re.DOTALL)
    if gauge_draw is None:
        raise AssertionError("allocation gauge draw helper not found")
    require(gauge_draw.group(1), r"GetSysColorBrush\(COLOR_HIGHLIGHT\)", "allocation gauge uses the system highlight color")
    require(ui_resources, r'CONTROL\s+""\s*,\s*ID_MON_GAUGE,\s*"STATIC",\s*SS_OWNERDRAW', "monitor dialog defines an owner-drawn gauge control")
    require(ui_resources, r"ID_MON_PERCENT", "monitor dialog exposes the utilization percentage")
    require(memory_gauge_notes, r"not a measurement of resident physical RAM", "gauge metric semantics are documented")
    require(memory_gauge_notes, r"disk_size_bytes", "gauge capacity denominator is documented")
    require(ui, r"snapshot\.resize_status\s*!=\s*AIMTK_RESIZE_STATUS_PARTIAL", "partial resize disables further growth")
    virtual_release = re.search(
        r"static void free_virtual_block\(void \*base\)(.*?)\n\}",
        ramdyn,
        re.DOTALL,
    )
    if virtual_release is None:
        raise AssertionError("virtual backing release helper not found")
    require(virtual_release.group(1), r"SecureZeroMemory\(base,\s*mem_block_size\)", "virtual backing block is securely cleared")
    require(
        virtual_release.group(1),
        r"SecureZeroMemory\(base,\s*mem_block_size\)[\s\S]*?VirtualFree\([\s\S]*?NtFreeVirtualMemory\(",
        "virtual backing block is cleared before the allocator release calls",
    )
    awe_release = re.search(
        r"static BOOL awe_free_pages\(ULONG_PTR \*page_count,\s*ULONG_PTR \*pfn_ptr\)(.*?)\n\}",
        ramdyn,
        re.DOTALL,
    )
    if awe_release is None:
        raise AssertionError("AWE backing release helper not found")
    require(
        awe_release.group(1),
        r"awe_map_pages\(requested_pages,\s*pfn_ptr\)[\s\S]*?SecureZeroMemory\(virtual_mem_ptr,\s*bytes_to_zero\)[\s\S]*?MapUserPhysicalPages\(virtual_mem_ptr,\s*requested_pages,\s*NULL\)[\s\S]*?FreeUserPhysicalPages\(",
        "AWE pages are cleared while mapped, unmapped, and only then freed",
    )
    require(
        awe_release.group(1),
        r"\*page_count > \(ULONG_PTR\)\(mem_block_size / sys\.dwPageSize\)",
        "AWE zeroization is bounded to the reserved mapping window",
    )
    if len(re.findall(r"FreeUserPhysicalPages\s*\(", ramdyn)) != 1:
        raise AssertionError("all AWE page releases must use the secure-zero helper")
    require(secure_zero_notes, r"does not claim to wipe", "secure-zero limitations are documented")
    require(secure_zero_notes, r"full-block UNMAP", "virtual and AWE runtime wipe tests are documented")

    require(ramdyn, r"static BOOL mem_write\s*\(", "write handler reports allocation failure")
    require(ramdyn, r"static BOOL AWE_mem_read\s*\(", "AWE read handler reports mapping failure")
    require(ramdyn, r"static BOOL AWE_mem_write\s*\(", "AWE write handler reports mapping/allocation failure")
    require(ramdyn, r"static BOOL AWE_trim_process\s*\(", "AWE UNMAP handler reports mapping/release failure")
    require(ramdyn, r"resp_block->errorno\s*=\s*io_success\s*\?\s*0\s*:\s*1", "proxy response reports failed I/O")
    require(ramdyn, r"resp_block->length\s*=\s*io_success\s*\?\s*req_block->length\s*:\s*0", "failed reads do not return stale data")
    require(ramdyn, r"static BOOL allocate_nt_region\s*\(", "checked startup metadata allocator")
    require(ramdyn, r"static BOOL resolve_volume_mount_path\s*\(", "folder-mounted cleanup uses a dedicated volume-path resolver")
    require(ramdyn, r"GetVolumeNameForVolumeMountPointW\(mount_root,\s*volume_path,\s*\(DWORD\)volume_path_chars\)", "cleanup resolves mount paths using the volume mount-point API")
    require(ramdyn, r"if\s*\(dir_mount_point\s*&&\s*!resolve_volume_mount_path\(drive_arg,\s*volume_path,\s*_countof\(volume_path\)\)\)\s*\{\s*h_vol\s*=\s*INVALID_HANDLE_VALUE;\s*goto close_vol_handle;", "cleanup skips cycles when the mount point cannot be resolved")
    require(ramdyn, r"close_vol_handle:\s*if\s*\(h_vol\s*!=\s*INVALID_HANDLE_VALUE\)\s*NtClose\(h_vol\);", "cleanup safely releases only a valid volume handle")
    require(ramdyn, r"fail_metadata_allocation\(L\"AWE PFN table\"\)", "AWE metadata allocation failure aborts startup")
    require(ramdyn, r"fail_metadata_allocation\(L\"virtual backing table\"\)", "virtual metadata allocation failure aborts startup")
    if len(re.findall(r"if\s*\(!awe_map_pages\s*\(", ramdyn)) < 4:
        raise AssertionError("AWE read/write/UNMAP/image preload must check physical-page mappings")
    if len(re.findall(r"FreeUserPhysicalPages\s*\(", ramdyn)) != 1:
        raise AssertionError("all AWE physical-page releases must use the checked release helper")
    require(manifest, r"requireAdministrator", "UI elevation required for control mapping")
    require(notes, r"NTFS", "documented first-release NTFS scope")
    require(notes, r"Required Windows test matrix before deployment", "documented Windows runtime test matrix")
    require(service, r"scan_dir_copy\(i,\s*j\);\s*/\* Pruning is destructive\.", "copy traversal precedes destructive pruning")
    require(service, r"if\s*\(mode\s*!=\s*SYNC_MODE_SLEEP\s*&&\s*\(flags\s*&\s*0x0c\)\s*==\s*0x0c\s*&&\s*sync_error_count\s*==\s*0\)\s*scan_dir_delete\(i,\s*j,\s*FALSE\)", "suspend synchronization skips destructive pruning; other modes prune only after copy success")
    require(service, r"#define\s+SYNC_MODE_SLEEP\s+4", "dedicated suspend synchronization mode")
    require(service, r"#define\s+SYNC_SLEEP_FLAG\s+0x10", "per-profile suspend synchronization flag")
    require(service, r"#define\s+SYNC_SLEEP_BUDGET_MS\s+1200", "bounded suspend traversal budget")
    require(service, r"SERVICE_ACCEPT_POWEREVENT", "service accepts power notifications")
    require(service, r"case SERVICE_CONTROL_POWEREVENT:\s*if\s*\(\(dwEventType\s*==\s*PBT_APMSUSPEND\s*\|\|\s*dwEventType\s*==\s*PBT_APMRESUMECRITICAL\)[\s\S]*?SetEvent\(sleep_sync_request_event\);\s*return NO_ERROR;", "service queues pre-suspend and critical-resume work and promptly returns from HandlerEx")
    require(service, r"static DWORD WINAPI sleep_sync_thread\(LPVOID lpParam\)[\s\S]*?save_ramdisk\(\(LPVOID\)\(ULONG_PTR\)SYNC_MODE_SLEEP\)", "dedicated worker performs suspend synchronization")
    service_main = re.search(r"static void __stdcall SvcMain\(.*?\n\}", service, re.DOTALL)
    if service_main is None:
        raise AssertionError("service main entry point not found")
    service_main_source = service_main.group(0)
    shutdown_worker = re.search(r"static DWORD WINAPI shutdown_sync_thread\(.*?\n\}", service, re.DOTALL)
    shutdown_handler = re.search(r"static DWORD __stdcall HandlerEx\(.*?\n\}", service, re.DOTALL)
    save_worker = re.search(r"static DWORD __stdcall save_ramdisk\(.*?\n\}", service, re.DOTALL)
    if shutdown_worker is None or shutdown_handler is None or save_worker is None:
        raise AssertionError("shutdown sync worker or handler not found")
    require(service, r"#define SYNC_EXCLUDED_MAX_CHARS 500", "service uses the CLI-supported SyncExcluded character limit")
    require(service, r"#define SYNC_EXCLUDED_MAX_ENTRIES \(SYNC_EXCLUDED_MAX_CHARS / 2 \+ 1\)", "service exclusion table accommodates the maximum number of one-character LF-delimited entries")
    excluded_reader = re.search(r"static BOOL load_sync_excluded_list\(.*?\n\}", service, re.DOTALL)
    excluded_parser = re.search(r"static BOOL parse_sync_excluded_list\(.*?\n\}", service, re.DOTALL)
    if excluded_reader is None or excluded_parser is None:
        raise AssertionError("synchronization exclusion reader/parser not found")
    require(excluded_reader.group(0), r"RegQueryValueExW", "service reads the per-profile SyncExcluded value")
    require(excluded_reader.group(0), r"result == ERROR_FILE_NOT_FOUND[\s\S]*?return TRUE", "missing SyncExcluded value means an empty exclusion list")
    require(excluded_reader.group(0), r"type != REG_SZ", "service rejects non-string SyncExcluded registry values")
    require(excluded_reader.group(0), r"bytes < sizeof\(WCHAR\)[\s\S]*?bytes > cch_buffer \* sizeof\(WCHAR\)[\s\S]*?bytes % sizeof\(WCHAR\)", "service bounds and aligns SyncExcluded registry data")
    require(excluded_reader.group(0), r"buffer\[chars - 1\] != 0[\s\S]*?lstrlenW\(buffer\) != chars - 1", "service requires a complete REG_SZ without embedded NULs")
    require(excluded_parser.group(0), r"\*cursor != L'\\r'", "service parser recognizes CR separators")
    require(excluded_parser.group(0), r"\*cursor != L'\\n'", "service parser recognizes LF separators")
    require(excluded_parser.group(0), r"excluded_list\[count\+\+\] = line_start", "service retains every nonempty exclusion line")
    require(excluded_parser.group(0), r"count >= _countof\(excluded_list\) - 1[\s\S]*?return FALSE", "service rejects exclusion-list overflow instead of silently truncating")
    require(save_worker.group(0), r"load_sync_excluded_list[\s\S]*?parse_sync_excluded_list[\s\S]*?set_sync_error[\s\S]*?goto disk_finished;[\s\S]*?scan_dir_copy", "invalid exclusion data aborts the profile before copying or pruning")

    require(save_worker.group(0), r"wait_ms = \(mode == SYNC_MODE_PERIODIC \|\| mode == SYNC_MODE_SHUTDOWN\) \? 5000[\s\S]*?if \(mode == SYNC_MODE_SHUTDOWN\) service_update_stop_progress\(\);", "shutdown sync reports SCM progress while waiting for the global sync mutex")
    require(shutdown_worker.group(0), r"save_ramdisk\([\s\S]*?SYNC_MODE_SHUTDOWN[\s\S]*?InterlockedExchange\(&shutdown_sync_exit_code[\s\S]*?SetEvent\(stop_event\)", "shutdown worker publishes sync result before releasing service wait")
    require(shutdown_handler.group(0), r"CreateThread\(NULL, 0, shutdown_sync_thread[\s\S]*?InterlockedExchange\(&shutdown_sync_exit_code[\s\S]*?SetEvent\(stop_event\)", "shutdown thread creation failure is propagated and releases service wait")
    require(save_worker.group(0), r"stop:[\s\S]*?return overall_error", "sync operation returns its error to the shutdown wrapper")
    if "if (mode == SYNC_MODE_SHUTDOWN && stop_event) SetEvent(stop_event);" in save_worker.group(0):
        raise AssertionError("save_ramdisk must not wake SvcMain before its shutdown result is published")
    require(service_main_source, r"if \(wait_result == WAIT_OBJECT_0 && !startup_error &&[\s\S]*?shutdown_started[\s\S]*?shutdown_sync_exit_code", "service propagates shutdown sync errors after the shutdown completion signal")
    sleep_worker = re.search(r"static DWORD WINAPI sleep_sync_thread\(.*?\n\}", service, re.DOTALL)
    periodic_worker = re.search(r"static DWORD WINAPI periodic_sync_thread\(.*?\n\}", service, re.DOTALL)
    if sleep_worker is None or periodic_worker is None:
        raise AssertionError("service worker entry point not found")
    require(sleep_worker.group(0), r"wait_result == WAIT_FAILED[\s\S]*?return wait_error \? wait_error : ERROR_GEN_FAILURE", "suspend worker reports wait failures in its thread exit code")
    require(periodic_worker.group(0), r"shutdown_started[\s\S]*?WaitForSingleObject\(stop_event, INFINITE\)", "periodic worker remains alive and idle until shutdown sync completes")
    require(periodic_worker.group(0), r"wait_result == WAIT_FAILED[\s\S]*?return wait_error \? wait_error : ERROR_GEN_FAILURE", "periodic worker reports wait failures in its thread exit code")
    require(service_main_source, r"HANDLE periodic_thread = NULL, sleep_thread = NULL", "service worker handles are initialized before startup")
    require(service_main_source, r"HANDLE worker_wait_handles\[3\]", "service retains explicit handles for both workers and the stop event")
    require(service_main_source, r"worker_wait_handles\[0\] = stop_event[\s\S]*?worker_wait_handles\[2\] = sleep_thread", "service wait set includes the stop event and both workers")
    require(service_main_source, r"WaitForMultipleObjects\(3, worker_wait_handles, FALSE, INFINITE\)", "service detects unexpected worker termination instead of waiting only for stop requests")
    require(service_main_source, r"wait_result == WAIT_OBJECT_0 \+ 1[\s\S]*?failed_thread = periodic_thread[\s\S]*?wait_result == WAIT_OBJECT_0 \+ 2[\s\S]*?failed_thread = sleep_thread", "service distinguishes which worker terminated")
    require(service_main_source, r"GetExitCodeThread\(failed_thread, &worker_exit_code\)[\s\S]*?ERROR_SERVICE_NOT_ACTIVE", "service reports worker exit status and rejects silent zero-code termination")
    require(service_main_source, r"if \(startup_error\)[\s\S]*?service_begin_stop_pending\(SERVICE_STOP_WAIT_HINT_MS\)[\s\S]*?SetEvent\(stop_event\)", "service reports unexpected worker termination and stops the remaining worker")
    require(service, r"static BOOL sync_abort_requested\(void\)[\s\S]*?WaitForSingleObject\(stop_event, 0\) == WAIT_OBJECT_0[\s\S]*?set_sync_error\(ERROR_OPERATION_ABORTED\)[\s\S]*?return sync_deadline_expired\(\)", "active synchronization observes service stop requests and records cancellation")
    require(shutdown_handler.group(0), r"case SERVICE_CONTROL_STOP:\s*if \(InterlockedCompareExchange\(&shutdown_started, 0, 0\)\) return NO_ERROR;\s*service_begin_stop_pending\(SERVICE_STOP_WAIT_HINT_MS\);\s*if \(stop_event\) SetEvent\(stop_event\);\s*return NO_ERROR;\s*case SERVICE_CONTROL_INTERROGATE:", "ordinary service stop reports STOP_PENDING before signaling worker cancellation")
    copy_worker = re.search(r"static BOOL copy_file\(.*?\n\}", service, re.DOTALL)
    delete_worker = re.search(r"static void scan_dir_delete\(.*?\n\}", service, re.DOTALL)
    if copy_worker is None or delete_worker is None:
        raise AssertionError("copy or pruning worker not found")
    require(copy_worker.group(0), r"sync_abort_requested\(\)[\s\S]*?BackupRead[\s\S]*?BackupWrite", "file copy checks cancellation between backup I/O chunks")
    require(copy_worker.group(0), r"if \(temp_created\)[\s\S]*?DeleteFileW\(temp_path\)", "cancelled file copies remove their temporary sibling file")
    if "SetServiceStatus(" in copy_worker.group(0):
        raise AssertionError("file copy must not spam service status updates while RUNNING")
    require(delete_worker.group(0), r"if \(sync_abort_requested\(\)\) return;[\s\S]*?scan_dir_delete\([\s\S]*?\);\s*\}\s*if \(sync_abort_requested\(\)\) break;\s*if \(del_recurs[\s\S]*?if \(sync_abort_requested\(\)\) break;\s*if \(RemoveDirectoryW", "destructive pruning stops after recursive cancellation and before removing the parent directory")
    require(delete_worker.group(0), r"else if \(del_recurs \|\| !source_exist\) \{\s*if \(sync_abort_requested\(\)\) break;[\s\S]*?if \(sync_abort_requested\(\)\) break;\s*if \(DeleteFileW", "destructive pruning checks cancellation before deleting a file")
    require(delete_worker.group(0), r"path_dest\[index_dest \+ name_size - 1\] = 0;\s*if \(sync_abort_requested\(\)\) break;\s*if \(\(entry\.dwFileAttributes & FILE_ATTRIBUTE_READONLY\)", "directory pruning checks cancellation before changing read-only attributes")
    require(service, r"static void service_update_stop_progress\(void\)[\s\S]*?now - service_status_last_checkpoint_tick >= SERVICE_STATUS_CHECKPOINT_INTERVAL_MS[\s\S]*?SvcStatus\.dwCheckPoint\+\+[\s\S]*?SetServiceStatus", "SCM stop checkpoints are rate-limited during actual work")
    require(service, r"InitializeCriticalSection\(&service_status_lock\);[\s\S]*?StartServiceCtrlDispatcher\(DispatchTable\)[\s\S]*?DeleteCriticalSection\(&service_status_lock\);", "service status lock spans the service dispatcher lifetime")
    require(service_main_source, r"RegisterServiceCtrlHandlerEx[\s\S]*?if\s*\(!SvcStatusHandle\)", "service handles control-handler registration failure")
    require(service_main_source, r"SERVICE_START_PENDING", "service reports start-pending before initializing workers")
    require(service_main_source, r"if\s*\(!periodic_thread\)[\s\S]*?goto startup_failed", "service aborts startup if periodic worker creation fails")
    require(service_main_source, r"if\s*\(!sleep_thread\)[\s\S]*?goto startup_failed", "service aborts startup if suspend worker creation fails")
    if service_main_source.index("CreateThread(NULL, 0, periodic_sync_thread") > service_main_source.index("SvcStatus.dwCurrentState = SERVICE_RUNNING"):
        raise AssertionError("service must start periodic worker before reporting RUNNING")
    if service_main_source.index("CreateThread(NULL, 0, sleep_sync_thread") > service_main_source.index("SvcStatus.dwCurrentState = SERVICE_RUNNING"):
        raise AssertionError("service must start suspend worker before reporting RUNNING")
    require(service_main_source, r"startup_failed:[\s\S]*?SetEvent\(stop_event\)[\s\S]*?WaitForSingleObject\(periodic_thread, INFINITE\)[\s\S]*?WaitForSingleObject\(sleep_thread, INFINITE\)", "service stops and joins partially created workers after startup failure")
    require(service_main_source, r"service_report_stopped\(startup_error\)", "service reports startup and worker-wait failures to the SCM")
    service_entry = re.search(r"int __stdcall wWinMain\(.*?\n\}", service, re.DOTALL)
    if service_entry is None:
        raise AssertionError("service process entry point not found")
    require(service_entry.group(0), r"if\s*\(!StartServiceCtrlDispatcher\(DispatchTable\)\)[\s\S]*?GetLastError\(\)", "service propagates dispatcher startup errors")
    require(service_entry.group(0), r"svc_main_exit_code != ERROR_SUCCESS[\s\S]*?exit_code = svc_main_exit_code", "service propagates service-main initialization errors as process exit status")
    require(service, r"WaitForMultipleObjects\(2, wait_handles, FALSE, INFINITE\)", "suspend worker exits when the service stop event is signaled")
    require(service, r"WaitForSingleObject\(sleep_thread, INFINITE\)", "service joins the suspend worker before stopping")
    require(service, r"sync_deadline_tick\s*=\s*mode\s*==\s*SYNC_MODE_SLEEP\s*\?\s*GetTickCount64\(\)\s*\+\s*SYNC_SLEEP_BUDGET_MS\s*:\s*0", "suspend sync has a bounded traversal target")
    require(ui, r"static BOOL create_directory_component\(LPCWSTR path\)[\s\S]*?ERROR_ALREADY_EXISTS[\s\S]*?FILE_ATTRIBUTE_REPARSE_POINT", "standard folder creation accepts only existing non-reparse directories")
    folders_header = read("inc/folders.h")
    require(ui, r'#include "..\\inc\\folders.h"', "UI shares the folder-list validator")
    require(cli, r'#include "..\\inc\\folders.h"', "CLI shares the folder-list validator")
    require(folders_header, r"AIMTK_DEFAULT_AUTO_FOLDER_LIST", "default folder list is centralized")
    for relative_path in (r"Temp\User", r"Temp\System",
                          r"AppDataLocal_Redirects\Microsoft\EdgeCache",
                          r"AppDataLocal_Redirects\Thinstall",
                          r"AppDataLocal_Redirects\CrashDumps",
                          r"AppDataLocal_Redirects\DjVuImager",
                          r"AppDataLocal_Redirects\Lege\djvu_temp",
                          r"AppDataLocal_Redirects\EBWebView\Crashpad",
                          r"GBE\backup", r"GBE\output",
                          r"AppDataLocal_Redirects\.Icecream Ebook Reader\Bookshelf",
                          r"AppDataLocal_Redirects\.Icecream Ebook Reader\Import"):
        require(folders_header, re.escape(relative_path.replace("\\", "\\\\")),
                f"default folder list includes {relative_path}")
    require(folders_header, r"AIMTKValidateRelativeFolderPath", "relative path validator is shared")
    require(folders_header, r"component_length == 2[\s\S]*?path\[component_start \+ 1\] == L'\.'", "folder paths reject parent traversal")
    require(folders_header, r"AIMTKFolderComponentIsReserved", "folder paths reject reserved DOS device names")
    require(ui, r"create_ramdisk_standard_folders\(LPCWSTR volume_root, LPCWSTR folder_list\)", "folder creation consumes configured list rather than a fixed array")
    require(ui, r"create_ramdisk_subdirectory\(volume_root, relative_path\)", "folder creation remains idempotent and reparse-safe")
    require(ui, r"AutoFoldersProc", "UI exposes a configurable startup folder editor")
    require(ui, r"EM_LIMITTEXT", "folder editor enforces bounded input")
    require(ui, r"ID_PBUTTON6", "folder editor is reachable from the configuration UI")
    require(ui, r"RegSetValueExW\(registry_key, L\"AutoFolders\"", "UI persists the global folder list")
    require(ui, r"read_auto_folder_setting\(registry_key, key_name,[\s\S]*?reg_auto_folders", "startup reads the per-profile folder list with validated registry access")
    require(ui, r"wcscmp\(list\[i\], L\"AutoFolders\"\)", "profile copy persists custom folder lists")
    require(cli, r'L"AutoFolders", REG_SZ, AIMTK_AUTO_FOLDER_LIST_MAX_CHARS', "CLI imports and exports AutoFolders")
    require(cli, r"AIMTKValidateAutoFolderList", "CLI validates custom folder paths")
    require(ui, r"if \(!mount_file && temp_folder && !create_ramdisk_standard_folders\(path_vol, auto_folders\)\)", "interactive in-memory RAM-disk creation applies the configured folder list")
    require(ui, r"if \(reg_temp_folder && !create_ramdisk_standard_folders\(path_vol, reg_auto_folders\)\)", "Windows startup creates each configured profile folder")
    require(ui, r"Create startup folders", "folder option label describes startup folder creation")
    require(ui_resources, r'AUTOCHECKBOX "Create startup folders", ID_CHECK3', "resource fallback label matches the configurable startup-folder option")
    require(ui_resources, r"One relative folder path per line, relative to the RAM-disk root\. Leave blank to create none\.[\s\S]*?Absolute paths and '\.\.' components are rejected[\s\S]*?Maximum list length: 8,191 characters", "folder editor explains relative paths, empty-list behavior, validation, and list limit")
    require(ui, r"Creates each configured relative path after formatting a memory-backed RAM disk\. Image files are not affected\.", "folder tooltip explains the actual memory-backed creation scope")
    lang_loader = re.search(r"static BOOL load_lang\(void\)\s*\{[\s\S]*?\n\}", ui, re.DOTALL)
    if lang_loader is None:
        raise AssertionError("language file loader not found")
    require(lang_loader.group(0), r"if \(h == INVALID_HANDLE_VALUE\)\s*return FALSE", "language loader rejects a missing language file")
    require(lang_loader.group(0), r"!GetFileSizeEx\(h, &size\)[\s\S]*?size\.QuadPart % sizeof\(WCHAR\)[\s\S]*?CloseHandle\(h\)[\s\S]*?return FALSE", "language loader validates file size and WCHAR alignment")
    require(lang_loader.group(0), r"if \(!buf\)[\s\S]*?CloseHandle\(h\)[\s\S]*?return FALSE", "language loader handles allocation failure")
    require(lang_loader.group(0), r"!ReadFile\(h, buf,[\s\S]*?dw != \(DWORD\)size\.QuadPart[\s\S]*?VirtualFree\(buf, 0, MEM_RELEASE\)[\s\S]*?return FALSE", "language loader rejects failed or partial reads")
    require(lang_loader.group(0), r"buf\[dw / sizeof\(WCHAR\)\] = 0", "language loader terminates the bounded input buffer")
    require(lang_loader.group(0), r"if \(!t\[i\]\)[\s\S]*?ZeroMemory\(t, sizeof\(t\)\)[\s\S]*?VirtualFree\(buf, 0, MEM_RELEASE\)[\s\S]*?return FALSE", "language loader accepts only complete translation tables")
    require(lang_loader.group(0), r"VirtualFree\(buf, 0, MEM_RELEASE\)", "language loader releases buffers on invalid input")
    require(lang_loader.group(0), r"t\[\] points into buf[\s\S]*?return TRUE", "language loader retains the successful translation buffer")
    require(ui, r"if \(!load_lang\(\)\)\s*\{\s*MessageBoxA\(NULL, \"Cannot load a complete translation table from lang[.]txt[.][^\"]*\", \"AIM Toolkit\", MB_ICONERROR\);\s*return 1;\s*\}", "UI startup stops before using missing or incomplete translations")
    auto_folder_reader = re.search(r"static BOOL read_auto_folder_setting\(.*?\n\}", ui, re.DOTALL)
    if auto_folder_reader is None:
        raise AssertionError("AutoFolders registry reader not found")
    require(auto_folder_reader.group(0), r"RegQueryValueExW", "startup reads AutoFolders from the registry")
    require(auto_folder_reader.group(0), r"type != REG_SZ", "startup rejects non-string AutoFolders registry values")
    require(auto_folder_reader.group(0), r"bytes < sizeof\(WCHAR\)[\s\S]*?bytes > cch_buffer \* sizeof\(WCHAR\)[\s\S]*?bytes % sizeof\(WCHAR\)", "startup bounds and validates AutoFolders registry byte length")
    require(auto_folder_reader.group(0), r"buffer\[chars - 1\] != 0", "startup requires the registry string terminator within the reported byte count")
    require(auto_folder_reader.group(0), r"wcslen\(buffer\) != chars - 1", "startup rejects embedded NULs in stored folder lists")
    require(auto_folder_reader.group(0), r"AIMTKValidateAutoFolderList", "startup validates stored folder paths before use")
    require(ui, r'read_auto_folder_setting\(registry_key, key_name,[\s\S]*?!read_auto_folder_setting\(registry_key, L"AutoFolders"', "invalid per-profile list falls back to the global setting")
    require(ui, r'if \(!read_auto_folder_setting\(registry_key, L"AutoFolders"[\s\S]*?AIMTK_DEFAULT_AUTO_FOLDER_LIST', "invalid global list falls back to built-in defaults")
    require(ui, r"Allocation unit size:", "format-size control uses the Windows allocation-unit terminology")
    require(ui, r"static DWORD cluster = 0, quick_format = TRUE", "new profiles default to quick format for newly created RAM disks")
    require(ui, r"reg_quick_format = TRUE", "startup profiles without a saved format preference default to quick format")
    require(ui, r"ID_CHECK13", "Data tab exposes suspend synchronization option")
    require(ui, r"IsDlgButtonChecked\(hDlg, ID_CHECK13\)\s*<<\s*4", "suspend synchronization option persists in profile flags")
    require(ui, r"sync_active\s*=\s*\(sync_flags\s*\|\|\s*IsDlgButtonChecked\(hDlg, ID_CHECK13\)\s*\|\|\s*sync_interval\)\s*&&\s*image_file\[0\]", "sleep-only profiles can configure copy policies")
    require(sync_notes, r"destination-only entries untouched", "documented prune-after-success semantics")
    require(sync_notes, r"best-effort synchronization on `PBT_APMSUSPEND`", "documented suspend synchronization policy")
    require(sync_notes, r"approximately two seconds", "documented operating-system suspend notification limit")
    require(sync_notes, r"queues a pass on `PBT_APMRESUMECRITICAL`", "critical suspend triggers a post-resume sync attempt")
    require(sync_notes, r"abrupt power loss still provides no recovery notification", "documented hard power-loss limitation")
    require(sync_notes, r"worker may be suspended mid-run and continue after resume", "documented asynchronous suspend-worker limitation")
    require(service, r"if\s*\(source_attrib\s*==\s*INVALID_FILE_ATTRIBUTES\s*&&\s*source_error\s*!=\s*ERROR_PATH_NOT_FOUND\s*&&\s*source_error\s*!=\s*ERROR_FILE_NOT_FOUND\)\s*\{\s*set_sync_error\(source_error\);\s*continue;\s*\}", "pruning skips entries whose source state cannot be queried")
    require(sync_notes, r"Only explicit file/path-not-found results authorize deletion", "documented conservative pruning error policy")
    require(service, r"if\s*\(attrib\s*==\s*INVALID_FILE_ATTRIBUTES\)\s*\{\s*error\s*=\s*GetLastError\(\);\s*if\s*\(error\s*!=\s*ERROR_FILE_NOT_FOUND\s*&&\s*error\s*!=\s*ERROR_PATH_NOT_FOUND\)\s*\{\s*/\* Unknown destination state must not authorize recursive traversal\. \*/\s*set_sync_error\(error\);\s*continue;\s*\}\s*\}", "copy traversal skips destination entries with unknown metadata state")
    require(service, r"else if\s*\(attrib\s*&\s*FILE_ATTRIBUTE_REPARSE_POINT\)\s*\{\s*/\* Never recurse through a destination junction/symlink when the\s*matching source entry is an ordinary directory\. \*/\s*set_sync_error\(ERROR_CANT_ACCESS_FILE\);\s*continue;\s*\}", "copy traversal refuses destination child reparse directories")
    require(sync_notes, r"destination child directory is a reparse point", "documented destination reparse-point traversal guard")
    require(sync_notes, r"external target contents unchanged", "documented destination junction regression test")

    # Model the shared C structure using fixed-width Windows scalar sizes.
    # The x64 ABI must remain stable across RamDyn and RamDiskUI builds.
    match = re.search(
        r"typedef struct _AIMTK_RAMDISK_TELEMETRY\s*\{(.*?)\}\s*AIMTK_RAMDISK_TELEMETRY",
        telemetry,
        re.DOTALL,
    )
    if match is None:
        raise AssertionError("telemetry struct declaration not found")
    declarations = re.findall(
        r"^\s*(?:volatile\s+)?(LONG64|LONG|DWORD|ULONGLONG)\s+(\w+)\s*;",
        match.group(1),
        re.MULTILINE,
    )
    ctypes_by_type = {
        "LONG": ctypes.c_int32,
        "LONG64": ctypes.c_int64,
        "DWORD": ctypes.c_uint32,
        "ULONGLONG": ctypes.c_uint64,
    }
    class TelemetryLayout(ctypes.Structure):
        _fields_ = [(name, ctypes_by_type[type_name]) for type_name, name in declarations]

    expected_offsets = {
        "resize_status": 144,
        "resize_request_bytes": 152,
        "resize_error": 160,
        "resize_supported": 164,
        "lifetime_read_bytes": 168,
        "lifetime_write_bytes": 176,
        "lifetime_peak_allocated_bytes": 184,
        "lifetime_max_read_bytes_per_sec": 192,
        "lifetime_max_write_bytes_per_sec": 200,
        "lifetime_stats_available": 208,
    }
    actual_offsets = {name: getattr(TelemetryLayout, name).offset for name in expected_offsets}
    if ctypes.sizeof(TelemetryLayout) != 216 or actual_offsets != expected_offsets:
        raise AssertionError(
            f"telemetry x64 layout mismatch: size={ctypes.sizeof(TelemetryLayout)}, "
            f"offsets={actual_offsets}"
        )

    print("Source-contract checks passed:")
    print("  - telemetry ABI v4, resize/lifetime statistics, and x64 layout (216 bytes)")
    print("  - driver, partition, and NTFS growth path symbols")
    print("  - metadata/cleanup synchronization and partial-failure reporting")
    print("  - UI protocol/capability checks and elevation manifest")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except AssertionError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        raise SystemExit(1)
