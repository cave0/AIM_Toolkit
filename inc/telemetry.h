#ifndef AIMTK_TELEMETRY_H
#define AIMTK_TELEMETRY_H

#include <windows.h>

#define AIMTK_TELEMETRY_MAGIC 0x4B544941UL /* "AITK" */
#define AIMTK_TELEMETRY_VERSION 4UL
#define AIMTK_TELEMETRY_STATE_INITIALIZING 0UL
#define AIMTK_TELEMETRY_STATE_RUNNING      1UL
#define AIMTK_TELEMETRY_STATE_FAILED       2UL

#define AIMTK_RESIZE_STATUS_IDLE           0L
#define AIMTK_RESIZE_STATUS_PENDING        1L
#define AIMTK_RESIZE_STATUS_IN_PROGRESS    2L
#define AIMTK_RESIZE_STATUS_SUCCEEDED      3L
#define AIMTK_RESIZE_STATUS_PARTIAL        4L
#define AIMTK_RESIZE_STATUS_FAILED         5L

/*
 * Shared between RamDyn.exe (writer) and RamDiskUI.exe (reader).
 * Keep this structure naturally aligned and append new fields only.
 * sequence is a seqlock: odd while the writer updates, even when stable.
 */
typedef struct _AIMTK_RAMDISK_TELEMETRY {
    volatile LONG sequence;
    DWORD magic;
    DWORD version;
    DWORD struct_size;
    DWORD state;
    DWORD process_id;
    DWORD allocation_method;
    DWORD reclamation_method;
    DWORD memory_block_size;
    DWORD numa_policy;       /* 0: default, 1: automatic, 2: preferred node */
    DWORD numa_preferred_node; /* AIMTK_NUMA_NODE_* sentinels or node number */
    ULONGLONG disk_size_bytes;
    ULONGLONG allocated_bytes;
    ULONGLONG peak_allocated_bytes;
    ULONGLONG read_bytes_total;
    ULONGLONG write_bytes_total;
    ULONGLONG trim_reclaimed_bytes;
    ULONGLONG other_released_bytes;
    ULONGLONG allocation_failures;
    ULONGLONG low_memory_warnings;
    ULONGLONG system_available_bytes;
    ULONGLONG system_total_bytes;
    ULONGLONG last_update_tick_ms;
    /* Control fields are outside the telemetry seqlock. One request at a time. */
    volatile LONG resize_status;
    volatile LONG64 resize_request_bytes;
    DWORD resize_error;
    DWORD resize_supported;
    ULONGLONG lifetime_read_bytes;
    ULONGLONG lifetime_write_bytes;
    ULONGLONG lifetime_peak_allocated_bytes;
    ULONGLONG lifetime_max_read_bytes_per_sec;
    ULONGLONG lifetime_max_write_bytes_per_sec;
    DWORD lifetime_stats_available;
} AIMTK_RAMDISK_TELEMETRY;

/* Case-insensitive FNV-1a hash over UTF-16 code units. */
static __inline DWORD AimtkTelemetryHash(LPCWSTR path)
{
    DWORD hash = 2166136261UL;
    WCHAR ch;

    if (!path) return hash;
    while ((ch = *path++) != 0) {
        if (ch == L'/') ch = L'\\';
        if (ch >= L'a' && ch <= L'z') ch -= (L'a' - L'A');
        hash = (hash ^ (DWORD)(ch & 0xff)) * 16777619UL;
        hash = (hash ^ (DWORD)(ch >> 8)) * 16777619UL;
    }
    return hash;
}

static __inline void AimtkTelemetryMappingName(LPCWSTR path, LPWSTR name, SIZE_T cchName)
{
    if (!name || !cchName) return;
    _snwprintf(name, cchName - 1, L"Global\\AIMtkRamDyn_%08lX", AimtkTelemetryHash(path));
    name[cchName - 1] = 0;
}

static __inline void AimtkTelemetryResizeEventName(LPCWSTR path, LPWSTR name, SIZE_T cchName)
{
    if (!name || !cchName) return;
    _snwprintf(name, cchName - 1, L"Global\\AIMtkRamDynResize_%08lX", AimtkTelemetryHash(path));
    name[cchName - 1] = 0;
}

#endif
