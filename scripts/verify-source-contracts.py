#!/usr/bin/env python3
"""Build-independent source-contract checks for AIM Toolkit Phase 4."""
from pathlib import Path
import ctypes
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
    manifest = read("RamDiskUI/manifest")
    notes = read("DEVELOPMENT_NOTES_PHASE4_RESIZE.md")
    sync_notes = read("DEVELOPMENT_NOTES_PERSISTENCE.md")

    require(telemetry, r"#define\s+AIMTK_TELEMETRY_VERSION\s+3UL", "telemetry ABI version 3")
    for field in ("resize_status", "resize_request_bytes", "resize_error", "resize_supported"):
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

    require(ui, r"AIMTK_TELEMETRY_VERSION", "UI checks telemetry ABI version")
    require(ui, r"resize_supported", "UI capability gating")
    require(ui, r"AIMTK_RESIZE_STATUS_PENDING", "UI request status handling")
    require(ui, r"snapshot\.resize_status\s*!=\s*AIMTK_RESIZE_STATUS_PARTIAL", "partial resize disables further growth")
    require(ramdyn, r"static BOOL mem_write\s*\(", "write handler reports allocation failure")
    require(ramdyn, r"static BOOL AWE_mem_read\s*\(", "AWE read handler reports mapping failure")
    require(ramdyn, r"static BOOL AWE_mem_write\s*\(", "AWE write handler reports mapping/allocation failure")
    require(ramdyn, r"static BOOL AWE_trim_process\s*\(", "AWE UNMAP handler reports mapping/release failure")
    require(ramdyn, r"resp_block->errorno\s*=\s*io_success\s*\?\s*0\s*:\s*1", "proxy response reports failed I/O")
    require(ramdyn, r"resp_block->length\s*=\s*io_success\s*\?\s*req_block->length\s*:\s*0", "failed reads do not return stale data")
    require(ramdyn, r"static BOOL allocate_nt_region\s*\(", "checked startup metadata allocator")
    require(ramdyn, r"mount_handle\s*=\s*CreateFileW\(drive_arg[\s\S]*?if\s*\(mount_handle\s*==\s*INVALID_HANDLE_VALUE\)\s*return\s+0;", "folder-mounted cleanup stops when the mount-point handle cannot be opened")
    require(ramdyn, r"DeviceIoControl\(mount_handle,\s*FSCTL_GET_REPARSE_POINT[\s\S]*?if\s*\(!DeviceIoControl[\s\S]*?CloseHandle\(mount_handle\);\s*return\s+0;", "folder-mounted cleanup stops when reparse query fails")
    require(ramdyn, r"mount_reparse->ReparseTag\s*!=\s*IO_REPARSE_TAG_MOUNT_POINT", "cleanup validates the mount-point reparse tag")
    require(ramdyn, r"mount_reparse->ReparseDataLength\s*<\s*8[\s\S]*?substitute_length\s*>\s*reparse_payload\s*-\s*substitute_offset", "cleanup validates reparse payload and substitute-name bounds")
    require(ramdyn, r"volume_path\[volume_chars\]\s*=\s*0;[\s\S]*?_wcsnicmp\(volume_path,\s*L\"\\\\\\?\\\\Volume\{\",\s*11\)", "cleanup requires a volume-GUID substitute target")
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
    require(service, r"if\s*\(\(flags\s*&\s*0x0c\)\s*==\s*0x0c\s*&&\s*sync_error_count\s*==\s*0\)\s*scan_dir_delete\(i,\s*j,\s*FALSE\)", "pruning is skipped after copy errors")
    require(sync_notes, r"destination-only entries untouched", "documented prune-after-success semantics")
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
    }
    actual_offsets = {name: getattr(TelemetryLayout, name).offset for name in expected_offsets}
    if ctypes.sizeof(TelemetryLayout) != 168 or actual_offsets != expected_offsets:
        raise AssertionError(
            f"telemetry x64 layout mismatch: size={ctypes.sizeof(TelemetryLayout)}, "
            f"offsets={actual_offsets}"
        )

    print("Source-contract checks passed:")
    print("  - telemetry ABI v3, resize protocol, and x64 layout (168 bytes)")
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
