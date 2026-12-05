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
    ui = read("RamDiskUI/RamDiskUI.c")
    manifest = read("RamDiskUI/manifest")
    notes = read("DEVELOPMENT_NOTES_PHASE4_RESIZE.md")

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
    require(manifest, r"requireAdministrator", "UI elevation required for control mapping")
    require(notes, r"NTFS", "documented first-release NTFS scope")
    require(notes, r"Required Windows test matrix before deployment", "documented Windows runtime test matrix")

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
