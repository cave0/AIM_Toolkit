#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#include <windows.h>
#include <winternl.h>
#include <ntstatus.h>
#include <ntsecapi.h>
#include <wtsapi32.h>
#include <stdio.h>
#include <stdlib.h>
#include <aclapi.h>
#include <ntdef.h>
#include <intrin.h>
#include "..\inc\imdproxy.h"
#pragma GCC diagnostic ignored "-Wunknown-pragmas"
#include "..\inc\common.h"
#include "..\inc\aimtk.h"
#include "..\inc\telemetry.h"
#include "..\inc\numa.h"
#include <sddl.h>

static BOOL (WINAPI *ImScsiCreateDevice)(HWND, HANDLE, PDEVICE_NUMBER, PLARGE_INTEGER, LPDWORD, PLARGE_INTEGER, LPDWORD, LPCWSTR, BOOL, LPWSTR, BOOL);
static HANDLE (WINAPI *ImScsiOpenDiskByDeviceNumber)(DEVICE_NUMBER, DWORD, LPDWORD);
static BOOL (WINAPI *ImScsiRescanScsiAdapter)();
static HANDLE (WINAPI *ImScsiOpenScsiAdapter)(LPBYTE);
static BOOL (WINAPI *ImScsiRemoveDeviceByNumber)(HWND, HANDLE, DEVICE_NUMBER);
typedef HANDLE (WINAPI *PFN_IMSCSI_OPEN_DISK_EX)(DEVICE_NUMBER, LPBYTE, PSTORAGE_DEVICE_NUMBER);
typedef HANDLE (WINAPI *PFN_IMSCSI_OPEN_ADAPTER_BY_PORT)(BYTE);
typedef BOOL (WINAPI *PFN_IMSCSI_EXTEND_DEVICE)(HWND, HANDLE, DEVICE_NUMBER, const PLARGE_INTEGER);

typedef struct {int newmode;} _startupinfo;
__declspec(dllimport) int __cdecl __wgetmainargs(int *_Argc, wchar_t ***_Argv, wchar_t ***_Env, int _DoWildCard, _startupinfo *_StartInfo);
NTSYSCALLAPI NTSTATUS NTAPI NtSetEvent(HANDLE EventHandle, PLONG PreviousState);
NTSYSCALLAPI NTSTATUS NTAPI NtSignalAndWaitForSingleObject(IN HANDLE SignalHandle, IN HANDLE WaitHandle, IN BOOLEAN Alertable, IN PLARGE_INTEGER Timeout OPTIONAL);
#define NtCurrentProcess() ( (HANDLE)(LONG_PTR) -1 )
NTSYSCALLAPI NTSTATUS NTAPI NtAllocateVirtualMemory(HANDLE ProcessHandle, PVOID *BaseAddress, ULONG_PTR ZeroBits, PSIZE_T RegionSize, ULONG AllocationType, ULONG Protect);
NTSYSCALLAPI NTSTATUS NTAPI NtFreeVirtualMemory(HANDLE ProcessHandle, PVOID *BaseAddress, PSIZE_T RegionSize, ULONG FreeType);
#define DISK_ATTRIBUTE_OFFLINE 0x0000000000000001
#define DISK_ATTRIBUTE_READ_ONLY 0x0000000000000002
typedef struct {
	DWORD     Version;
	BOOLEAN   Persist;
	BYTE      Reserved1[3];
	DWORDLONG Attributes;
	DWORDLONG AttributesMask;
	DWORD     Reserved2[4];
} SET_DISK_ATTRIBUTES;
#define IOCTL_DISK_SET_DISK_ATTRIBUTES CTL_CODE(IOCTL_DISK_BASE, 0x003d, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#define IOCTL_DISK_ARE_VOLUMES_READY CTL_CODE(IOCTL_DISK_BASE, 0x0087, METHOD_BUFFERED, FILE_READ_ACCESS)
#ifndef IOCTL_DISK_UPDATE_DRIVE_SIZE
#define IOCTL_DISK_UPDATE_DRIVE_SIZE CTL_CODE(IOCTL_DISK_BASE, 0x0032, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#endif
#ifndef IOCTL_DISK_GROW_PARTITION
#define IOCTL_DISK_GROW_PARTITION CTL_CODE(IOCTL_DISK_BASE, 0x0034, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#endif

#define DEF_BUFFER_SIZE (1 << 20)
#define MINIMAL_MEM (100 << 20)

#define MSG_WAIT 0x80000000
enum {LOW_MEM, ALLOC_ERR, AWE_ERR1, AWE_ERR2};

static IMDPROXY_INFO_RESP proxy_info = {};
static volatile LONG64 vol_size;
static ULONGLONG max_activity;
static LARGE_INTEGER clean_timer = {};
static unsigned int clean_ratio;
static char physical;
static ULONG alloc_flags = MEM_COMMIT | MEM_RESERVE;
static volatile LONG64 data_amount;
static volatile LONG64 read_bytes_total, write_bytes_total;
static volatile LONG64 trim_reclaimed_bytes, other_released_bytes, peak_allocated_bytes;
static volatile LONG64 allocation_failures, low_memory_warnings;
static volatile LONG64 lifetime_read_base, lifetime_write_base, lifetime_peak_base;
static volatile LONG64 lifetime_max_read_rate, lifetime_max_write_rate;
static HKEY lifetime_stats_key;
static BOOL lifetime_stats_available;
static volatile LONG awe_io_failed;
static volatile LONG telemetry_state = AIMTK_TELEMETRY_STATE_INITIALIZING;
static HANDLE telemetry_mapping;
static AIMTK_RAMDISK_TELEMETRY *telemetry_view;
static DWORD telemetry_allocation_method, telemetry_reclamation_method;
static DWORD numa_preferred_node = AIMTK_NUMA_NODE_DEFAULT;
static volatile LONG64 telemetry_disk_size;
static DWORD telemetry_memory_block_size;
static WCHAR *image_file_name, *format_param, *label, *drive_arg;
static DWORD sector_size, rem;
static WCHAR proxy_name[24];
static WCHAR txt[MAX_PATH + 320] = {};
static void **ptr_table, *virtual_mem_ptr = NULL;
static _Bool *allocated_block = NULL;
static volatile LONG64 n_block = 0;
static volatile _Bool report_offset = FALSE;
static __int64 cluster_offset = 0;
static VOLUME_BITMAP_BUFFER *clean_buf;
static NTSTATUS err;
static DWORD msg_resp;
static ULONGLONG err_lowmem_time = 0, err_alloc_time = 0;
static HANDLE current_process, h_event, h_image = INVALID_HANDLE_VALUE;
static SYSTEM_INFO sys;
static ULONG_PTR n_pages, *pfn = NULL;
static int mem_block_size, mem_block_size_mask, mem_block_size_shift;
static DWORD n_device;
static SIZE_T n_total_blocks;
static CRITICAL_SECTION metadata_lock;
static BOOL metadata_lock_ready;
/* Serializes volume-bitmap cleanup against capacity/partition/NTFS growth. */
static CRITICAL_SECTION cleanup_lock;
static BOOL cleanup_lock_ready;
static BOOL dynamic_ramdisk;
static volatile LONG resize_available;
static volatile LONG resize_ntfs_volume;
static DWORD physical_disk_number = 0xFFFFFFFFUL;
static WCHAR volume_guid_path[MAX_PATH];
static HANDLE resize_event, resize_ready_event;
static _Bool (*data_search)(void *ptr, int size);

static void disp_message(WCHAR *disp_text, WCHAR *arg, BOOL style);
static void disp_err_mem(unsigned char type);
static DWORD __stdcall Mount(LPVOID lpParam);
static DWORD __stdcall resize_worker(LPVOID lpParam);
static DWORD resize_dynamic_disk(ULONGLONG extend_bytes);

static void lifetime_query_value(LPCWSTR name, volatile LONG64 *value)
{
    DWORD type = 0, size = sizeof(ULONGLONG);
    ULONGLONG stored = 0;
    if (RegQueryValueExW(lifetime_stats_key, name, NULL, &type, (BYTE*)&stored, &size) == ERROR_SUCCESS &&
        type == REG_QWORD && size == sizeof stored && stored <= 0x7FFFFFFFFFFFFFFFULL)
        InterlockedExchange64(value, (LONG64)stored);
}

static BOOL lifetime_stats_init(void)
{
    HKEY root = NULL;
    WCHAR subkey[16];
    LONG result;
    _snwprintf(subkey, _countof(subkey), L"%08lX", AimtkTelemetryHash(drive_arg));
    result = RegCreateKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\AIM-tk\\Statistics", 0, NULL,
        REG_OPTION_NON_VOLATILE, KEY_QUERY_VALUE | KEY_SET_VALUE, NULL, &root, NULL);
    if (result != ERROR_SUCCESS) return FALSE;
    result = RegCreateKeyExW(root, subkey, 0, NULL, REG_OPTION_NON_VOLATILE,
        KEY_QUERY_VALUE | KEY_SET_VALUE, NULL, &lifetime_stats_key, NULL);
    RegCloseKey(root);
    if (result != ERROR_SUCCESS) return FALSE;
    lifetime_query_value(L"ReadBytes", &lifetime_read_base);
    lifetime_query_value(L"WriteBytes", &lifetime_write_base);
    lifetime_query_value(L"PeakBackingBytes", &lifetime_peak_base);
    lifetime_query_value(L"MaxReadBytesPerSec", &lifetime_max_read_rate);
    lifetime_query_value(L"MaxWriteBytesPerSec", &lifetime_max_write_rate);
    lifetime_stats_available = TRUE;
    return TRUE;
}

static BOOL lifetime_set_value(LPCWSTR name, ULONGLONG value)
{
    return lifetime_stats_key && RegSetValueExW(lifetime_stats_key, name, 0,
        REG_QWORD, (const BYTE*)&value, sizeof value) == ERROR_SUCCESS;
}

static BOOL lifetime_stats_save(ULONGLONG read_total, ULONGLONG write_total,
    ULONGLONG peak_bytes, ULONGLONG max_read_rate, ULONGLONG max_write_rate)
{
    if (!lifetime_stats_available) return FALSE;
    if (!lifetime_set_value(L"ReadBytes", read_total) ||
        !lifetime_set_value(L"WriteBytes", write_total) ||
        !lifetime_set_value(L"PeakBackingBytes", peak_bytes) ||
        !lifetime_set_value(L"MaxReadBytesPerSec", max_read_rate) ||
        !lifetime_set_value(L"MaxWriteBytesPerSec", max_write_rate)) {
        lifetime_stats_available = FALSE;
        return FALSE;
    }
    return TRUE;
}

static void telemetry_add_io(BOOL is_write, DWORD size)
{
    InterlockedExchangeAdd64(&data_amount, (LONG64)size);
    if (is_write)
        InterlockedExchangeAdd64(&write_bytes_total, (LONG64)size);
    else
        InterlockedExchangeAdd64(&read_bytes_total, (LONG64)size);
}

static LONG64 telemetry_allocated_blocks(void)
{
    return InterlockedCompareExchange64(&n_block, 0, 0);
}

static void telemetry_update_peak(void)
{
    LONG64 current = telemetry_allocated_blocks() * (LONG64)mem_block_size;
    LONG64 peak = InterlockedCompareExchange64(&peak_allocated_bytes, 0, 0);

    while (current > peak) {
        LONG64 previous = InterlockedCompareExchange64(&peak_allocated_bytes, current, peak);
        if (previous == peak) break;
        peak = previous;
    }
}

/* Treat uncertain AWE page ownership as a fatal RAM-disk I/O state. */
static void awe_mark_failed(void)
{
    InterlockedExchange(&awe_io_failed, 1);
    InterlockedExchange(&telemetry_state, AIMTK_TELEMETRY_STATE_FAILED);
}

static BOOL awe_map_pages(ULONG_PTR page_count, ULONG_PTR *pfn_ptr)
{
    DWORD error;

    if (InterlockedCompareExchange(&awe_io_failed, 0, 0)) {
        SetLastError(ERROR_IO_DEVICE);
        return FALSE;
    }
    if (MapUserPhysicalPages(virtual_mem_ptr, page_count, pfn_ptr))
        return TRUE;

    error = GetLastError();
    awe_mark_failed();
    SetLastError(error ? error : ERROR_GEN_FAILURE);
    return FALSE;
}

static BOOL awe_free_pages(ULONG_PTR *page_count, ULONG_PTR *pfn_ptr)
{
    ULONG_PTR requested_pages;
    DWORD error;
    SIZE_T bytes_to_zero;

    if (!page_count || !pfn_ptr || !*page_count || !virtual_mem_ptr ||
        !sys.dwPageSize || !mem_block_size ||
        *page_count > (ULONG_PTR)(mem_block_size / sys.dwPageSize) ||
        *page_count > ((SIZE_T)-1) / sys.dwPageSize) {
        awe_mark_failed();
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    requested_pages = *page_count;

    /* AWE pages may contain disk data. Clear them while mapped, then unmap
       before returning the physical frames to the system allocator. */
    if (!awe_map_pages(requested_pages, pfn_ptr))
        return FALSE;
    bytes_to_zero = (SIZE_T)requested_pages * sys.dwPageSize;
    SecureZeroMemory(virtual_mem_ptr, bytes_to_zero);

    if (!MapUserPhysicalPages(virtual_mem_ptr, requested_pages, NULL)) {
        error = GetLastError();
        awe_mark_failed();
        SetLastError(error ? error : ERROR_GEN_FAILURE);
        return FALSE;
    }

    *page_count = requested_pages;
    if (!FreeUserPhysicalPages(current_process, page_count, pfn_ptr)) {
        error = GetLastError();
        awe_mark_failed();
        SetLastError(error ? error : ERROR_GEN_FAILURE);
        return FALSE;
    }
    if (*page_count != requested_pages) {
        awe_mark_failed();
        SetLastError(ERROR_PARTIAL_COPY);
        return FALSE;
    }
    return TRUE;
}

static BOOL numa_node_exists(DWORD node)
{
	ULONGLONG available_bytes;
	return node <= 0xFFFFUL && GetNumaAvailableMemoryNodeEx((USHORT)node, &available_bytes);
}

static BOOL numa_current_node(DWORD *node)
{
	PROCESSOR_NUMBER processor;
	USHORT numa_node;
	if (!node) return FALSE;
	GetCurrentProcessorNumberEx(&processor);
	if (!GetNumaProcessorNodeEx(&processor, &numa_node) || numa_node == 0xFFFFU) return FALSE;
	*node = numa_node;
	return TRUE;
}

/* VirtualAllocExNuma treats the node as a preference and can fall back to
   memory on another node. Preserve the old NT allocation path when disabled. */
static void *allocate_virtual_block(SIZE_T size)
{
	PVOID base = NULL;
	SIZE_T region_size = size;
	DWORD preferred_node;
	if (numa_preferred_node == AIMTK_NUMA_NODE_DEFAULT) {
		err = NtAllocateVirtualMemory(NtCurrentProcess(), &base, 0, &region_size, alloc_flags, PAGE_READWRITE);
		if (err != STATUS_SUCCESS) return NULL;
		return base;
	}
	if (numa_preferred_node == AIMTK_NUMA_NODE_AUTO) {
		if (!numa_current_node(&preferred_node)) {
			base = VirtualAllocEx(current_process, NULL, size, alloc_flags, PAGE_READWRITE);
			if (!base) err = (NTSTATUS)GetLastError();
			return base;
		}
	} else {
		preferred_node = numa_preferred_node;
	}
	base = VirtualAllocExNuma(current_process, NULL, size, alloc_flags, PAGE_READWRITE, preferred_node);
	if (!base)
		base = VirtualAllocEx(current_process, NULL, size, alloc_flags, PAGE_READWRITE);
	if (!base) err = (NTSTATUS)GetLastError();
	return base;
}

static void free_virtual_block(void *base)
{
    if (!base) return;

    /* Wipe the complete backing block before releasing it to Windows. */
    SecureZeroMemory(base, mem_block_size);
	if (numa_preferred_node != AIMTK_NUMA_NODE_DEFAULT) {
		VirtualFree(base, 0, MEM_RELEASE);
	} else {
		SIZE_T region_size = 0;
		NtFreeVirtualMemory(NtCurrentProcess(), &base, &region_size, MEM_RELEASE);
	}
}

static BOOL try_allocate_awe_node(DWORD node, ULONG_PTR requested_pages, ULONG_PTR *pfn_ptr)
{
	ULONG_PTR allocated_pages = requested_pages;
	BOOL allocated = AllocateUserPhysicalPagesNuma(current_process, &allocated_pages, pfn_ptr, node);
	if (!allocated) return FALSE; /* API guarantees no frames on failure. */
	if (allocated_pages == requested_pages)
		return TRUE;
	if (allocated_pages)
		awe_free_pages(&allocated_pages, pfn_ptr);
	return FALSE;
}

/* AWE has an explicit-node allocator. Try the preferred node first, then
   other reported nodes, and finally the system allocator. Partial allocations
   are returned before trying the next node. */
static BOOL allocate_awe_pages(ULONG_PTR *allocated_pages, ULONG_PTR *pfn_ptr)
{
	ULONG highest_node, node;
	DWORD preferred_node = 0xFFFFFFFFUL;
	ULONG_PTR requested_pages = *allocated_pages;
	if (InterlockedCompareExchange(&awe_io_failed, 0, 0)) {
		SetLastError(ERROR_IO_DEVICE);
		*allocated_pages = 0;
		return FALSE;
	}
	if (numa_preferred_node == AIMTK_NUMA_NODE_DEFAULT)
		return AllocateUserPhysicalPages(current_process, allocated_pages, pfn_ptr);
	if (numa_preferred_node == AIMTK_NUMA_NODE_AUTO)
		numa_current_node(&preferred_node);
	else
		preferred_node = numa_preferred_node;
	if (preferred_node != 0xFFFFFFFFUL && try_allocate_awe_node(preferred_node, requested_pages, pfn_ptr)) {
		*allocated_pages = requested_pages;
		return TRUE;
	}
	if (InterlockedCompareExchange(&awe_io_failed, 0, 0)) {
		*allocated_pages = 0;
		SetLastError(ERROR_IO_DEVICE);
		return FALSE;
	}
	if (GetNumaHighestNodeNumber(&highest_node)) {
		for (node = 0; node <= highest_node && node <= 0xFFFFUL; node++) {
			if (node != preferred_node && numa_node_exists(node) &&
				try_allocate_awe_node(node, requested_pages, pfn_ptr)) {
				*allocated_pages = requested_pages;
				return TRUE;
			}
			if (InterlockedCompareExchange(&awe_io_failed, 0, 0)) {
				*allocated_pages = 0;
				SetLastError(ERROR_IO_DEVICE);
				return FALSE;
			}
			if (node == 0xFFFFUL) break;
		}
	}
	*allocated_pages = requested_pages;
	{
		BOOL allocated = AllocateUserPhysicalPages(current_process, allocated_pages, pfn_ptr);
		if (allocated && *allocated_pages == requested_pages)
			return TRUE;
		if (allocated && *allocated_pages &&
			!awe_free_pages(allocated_pages, pfn_ptr)) {
			*allocated_pages = 0;
			return FALSE;
		}
	}
	*allocated_pages = 0;
	SetLastError(ERROR_NOT_ENOUGH_MEMORY);
	return FALSE;
}

static BOOL allocate_nt_region(SIZE_T size, ULONG allocation_type, ULONG protection, PVOID *base)
{
    SIZE_T region_size = size;
    NTSTATUS status;

    if (!base || !size) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    *base = NULL;
    status = NtAllocateVirtualMemory(NtCurrentProcess(), base, 0, &region_size,
        allocation_type, protection);
    if (status != STATUS_SUCCESS) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }
    return TRUE;
}

static void fail_metadata_allocation(LPCWSTR component)
{
    WCHAR message[192];
    DWORD error = GetLastError();

    _snwprintf(message, _countof(message) - 1,
        L"RamDyn could not allocate required metadata (%s). Error %lu.",
        component, error);
    message[_countof(message) - 1] = 0;
    MessageBoxW(NULL, message, L"RamDyn", MB_OK | MB_ICONERROR);
    ExitProcess(1);
}

static void free_nt_region(void *base)
{
    SIZE_T region_size = 0;
    if (base) NtFreeVirtualMemory(NtCurrentProcess(), &base, &region_size, MEM_RELEASE);
}

static BOOL resize_prepare_metadata(SIZE_T new_total_blocks,
    void ***new_ptr_table, ULONG_PTR **new_pfn, _Bool **new_allocated_block)
{
    SIZE_T old_ptr_bytes, new_ptr_bytes, old_pfn_bytes, new_pfn_bytes;
    SIZE_T old_alloc_bytes, new_alloc_bytes, alloc_size;
    PVOID base;

    *new_ptr_table = NULL;
    *new_pfn = NULL;
    *new_allocated_block = NULL;
    if (new_total_blocks <= n_total_blocks) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    if (physical == 1) {
        if (!pfn || !allocated_block || n_pages == 0 ||
            n_total_blocks > ((SIZE_T)-1) / n_pages / sizeof(*pfn) ||
            new_total_blocks > ((SIZE_T)-1) / n_pages / sizeof(*pfn) ||
            new_total_blocks > ((SIZE_T)-1) / sizeof(*new_allocated_block)) {
            SetLastError(ERROR_INVALID_DATA);
            return FALSE;
        }
        old_pfn_bytes = n_total_blocks * n_pages * sizeof(*pfn);
        new_pfn_bytes = new_total_blocks * n_pages * sizeof(*pfn);
        old_alloc_bytes = n_total_blocks * sizeof(*allocated_block);
        new_alloc_bytes = new_total_blocks * sizeof(*allocated_block);

        base = NULL;
        alloc_size = new_pfn_bytes;
        if (NtAllocateVirtualMemory(NtCurrentProcess(), &base, 0, &alloc_size,
                MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE) != STATUS_SUCCESS) {
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
            return FALSE;
        }
        *new_pfn = (ULONG_PTR*)base;
        CopyMemory(*new_pfn, pfn, old_pfn_bytes);
        ZeroMemory((BYTE*)*new_pfn + old_pfn_bytes, new_pfn_bytes - old_pfn_bytes);

        base = NULL;
        alloc_size = new_alloc_bytes;
        if (NtAllocateVirtualMemory(NtCurrentProcess(), &base, 0, &alloc_size,
                MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE) != STATUS_SUCCESS) {
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
            free_nt_region(*new_pfn);
            *new_pfn = NULL;
            return FALSE;
        }
        *new_allocated_block = (_Bool*)base;
        CopyMemory(*new_allocated_block, allocated_block, old_alloc_bytes);
        ZeroMemory((BYTE*)*new_allocated_block + old_alloc_bytes,
            new_alloc_bytes - old_alloc_bytes);
        return TRUE;
    }

    if (!ptr_table || new_total_blocks > ((SIZE_T)-1) / sizeof(*ptr_table)) {
        SetLastError(ERROR_INVALID_DATA);
        return FALSE;
    }
    old_ptr_bytes = n_total_blocks * sizeof(*ptr_table);
    new_ptr_bytes = new_total_blocks * sizeof(*ptr_table);
    base = NULL;
    alloc_size = new_ptr_bytes;
    if (NtAllocateVirtualMemory(NtCurrentProcess(), &base, 0, &alloc_size,
            MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE) != STATUS_SUCCESS) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }
    *new_ptr_table = (void**)base;
    CopyMemory(*new_ptr_table, ptr_table, old_ptr_bytes);
    ZeroMemory((BYTE*)*new_ptr_table + old_ptr_bytes, new_ptr_bytes - old_ptr_bytes);
    return TRUE;
}

static DWORD resize_dynamic_disk(ULONGLONG extend_bytes)
{
    HMODULE aimapi = NULL;
    PFN_IMSCSI_OPEN_DISK_EX open_disk_ex;
    PFN_IMSCSI_OPEN_ADAPTER_BY_PORT open_adapter;
    PFN_IMSCSI_EXTEND_DEVICE extend_device;
    HANDLE disk = INVALID_HANDLE_VALUE, adapter = INVALID_HANDLE_VALUE, volume = INVALID_HANDLE_VALUE;
    STORAGE_DEVICE_NUMBER storage_number;
    BYTE port = IMSCSI_ANY_PORT_NUMBER;
    LARGE_INTEGER extend_size;
    DRIVE_LAYOUT_INFORMATION_EX layout;
    DISK_GROW_PARTITION grow_partition;
    DISK_GEOMETRY geometry;
    VOLUME_DISK_EXTENTS extents;
    WCHAR fs_name[32];
    DWORD sectors_per_cluster, bytes_per_sector, free_clusters, total_clusters;
    DWORD bytes_returned = 0, error = ERROR_SUCCESS;
    ULONGLONG old_disk_size, new_disk_size, old_volume_size, new_volume_size, max_mbr_sector_count;
    ULONGLONG old_blocks, new_blocks;
    SIZE_T old_total_blocks, new_total_blocks;
    void **new_ptr_table = NULL;
    ULONG_PTR *new_pfn = NULL;
    _Bool *new_allocated_block = NULL;
    BOOL result = FALSE;
    BOOL cleanup_gate_held = FALSE;
    LONGLONG target_sectors;

    if (!dynamic_ramdisk || h_image != INVALID_HANDLE_VALUE || !drive_arg ||
        !volume_guid_path[0] || !metadata_lock_ready || !cleanup_lock_ready) {
        return ERROR_NOT_SUPPORTED;
    }
    if (InterlockedCompareExchange(&telemetry_state, 0, 0) != AIMTK_TELEMETRY_STATE_RUNNING)
        return ERROR_NOT_READY;
    old_volume_size = (ULONGLONG)InterlockedCompareExchange64(&vol_size, 0, 0);
    if (!extend_bytes || extend_bytes > 0x7FFFFFFFFFFFFFFFULL ||
        sector_size == 0 || extend_bytes % sector_size != 0 || !old_volume_size ||
        proxy_info.file_size > 0x7FFFFFFFFFFFFFFFULL - extend_bytes ||
        old_volume_size > 0x7FFFFFFFFFFFFFFFULL - extend_bytes)
        return ERROR_INVALID_PARAMETER;

    /* The first implementation supports only the one-partition MBR layout
       created by Mount(), and only a mounted NTFS volume. */
    {
        WCHAR volume_root[MAX_PATH];
        SIZE_T root_length;
        lstrcpynW(volume_root, drive_arg, _countof(volume_root));
        root_length = wcslen(volume_root);
        if (root_length && volume_root[root_length - 1] != L'\\') {
            if (root_length + 1 >= _countof(volume_root)) return ERROR_FILENAME_EXCED_RANGE;
            volume_root[root_length++] = L'\\';
            volume_root[root_length] = 0;
        }
        if (!GetVolumeInformationW(volume_root, NULL, 0, NULL, NULL, NULL,
                fs_name, _countof(fs_name)))
            return GetLastError();
        if (_wcsicmp(fs_name, L"NTFS") != 0) return ERROR_NOT_SUPPORTED;
        if (!GetDiskFreeSpaceW(volume_root, &sectors_per_cluster, &bytes_per_sector,
                &free_clusters, &total_clusters))
            return GetLastError();
        if (!sectors_per_cluster || !bytes_per_sector) return ERROR_INVALID_DATA;
    }
    if (bytes_per_sector != sector_size ||
        extend_bytes % ((ULONGLONG)sectors_per_cluster * bytes_per_sector) != 0 ||
        old_volume_size % ((ULONGLONG)sectors_per_cluster * bytes_per_sector) != 0)
        return ERROR_INVALID_PARAMETER;

    old_disk_size = proxy_info.file_size;
    if (old_disk_size < old_volume_size ||
        old_disk_size - old_volume_size != MBR_SPACE)
        return ERROR_INVALID_DATA;
    new_disk_size = old_disk_size + extend_bytes;
    new_volume_size = old_volume_size + extend_bytes;
    if (new_disk_size < old_disk_size || new_volume_size < old_volume_size ||
        new_volume_size % bytes_per_sector != 0 ||
        (ULONGLONG)MBR_SPACE % bytes_per_sector != 0)
        return ERROR_ARITHMETIC_OVERFLOW;

    max_mbr_sector_count = ((ULONGLONG)0xFFFFFFFFULL) + 1;
    if (new_volume_size / bytes_per_sector > 0xFFFFFFFFULL ||
        (ULONGLONG)MBR_SPACE / bytes_per_sector +
        new_volume_size / bytes_per_sector > max_mbr_sector_count)
        return ERROR_DISK_FULL;

    ZeroMemory(&extents, sizeof extents);
    volume = CreateFileW(volume_guid_path, GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (volume == INVALID_HANDLE_VALUE) return GetLastError();
    if (!DeviceIoControl(volume, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, NULL, 0,
            &extents, sizeof extents, &bytes_returned, NULL)) {
        error = GetLastError();
        goto cleanup;
    }
    if (extents.NumberOfDiskExtents != 1) {
        error = ERROR_NOT_SUPPORTED;
        goto cleanup;
    }

    aimapi = LoadLibraryA("aimapi.dll");
    if (!aimapi) { error = GetLastError(); goto cleanup; }
    open_disk_ex = (PFN_IMSCSI_OPEN_DISK_EX)GetProcAddress(aimapi, "ImScsiOpenDiskByDeviceNumberEx");
    open_adapter = (PFN_IMSCSI_OPEN_ADAPTER_BY_PORT)GetProcAddress(aimapi, "ImScsiOpenScsiAdapterByScsiPortNumber");
    extend_device = (PFN_IMSCSI_EXTEND_DEVICE)GetProcAddress(aimapi, "ImScsiExtendDevice");
    if (!open_disk_ex || !open_adapter || !extend_device) {
        error = ERROR_PROC_NOT_FOUND;
        goto cleanup;
    }

    ZeroMemory(&storage_number, sizeof storage_number);
    disk = open_disk_ex((DEVICE_NUMBER)n_device, &port, &storage_number);
    if (disk == INVALID_HANDLE_VALUE) {
        error = GetLastError() ? GetLastError() : ERROR_DEV_NOT_EXIST;
        goto cleanup;
    }
    if (port == IMSCSI_ANY_PORT_NUMBER) {
        error = ERROR_DEV_NOT_EXIST;
        goto cleanup;
    }
    if (storage_number.DeviceType != FILE_DEVICE_DISK) {
        error = ERROR_INVALID_DATA;
        goto cleanup;
    }
    physical_disk_number = storage_number.DeviceNumber;
    if (extents.Extents[0].DiskNumber != physical_disk_number ||
        extents.Extents[0].StartingOffset.QuadPart != MBR_SPACE ||
        extents.Extents[0].ExtentLength.QuadPart != (LONGLONG)old_volume_size) {
        error = ERROR_INVALID_DATA;
        goto cleanup;
    }

    ZeroMemory(&layout, sizeof layout);
    if (!DeviceIoControl(disk, IOCTL_DISK_GET_DRIVE_LAYOUT_EX, NULL, 0,
            &layout, sizeof layout, &bytes_returned, NULL)) {
        error = GetLastError();
        goto cleanup;
    }
    if (layout.PartitionStyle != PARTITION_STYLE_MBR || layout.PartitionCount != 1 ||
        layout.PartitionEntry[0].PartitionNumber != 1 ||
        layout.PartitionEntry[0].StartingOffset.QuadPart != MBR_SPACE ||
        layout.PartitionEntry[0].PartitionLength.QuadPart != (LONGLONG)old_volume_size ||
        layout.PartitionEntry[0].Mbr.PartitionType != PARTITION_IFS) {
        error = ERROR_NOT_SUPPORTED;
        goto cleanup;
    }

    /* The cleaner caches bitmap sizing and volume geometry across a complete
       cleanup cycle. Stop it before changing partition/volume geometry. This
       lock is distinct from metadata_lock: proxy I/O does not take cleanup_lock,
       so FSCTL_EXTEND_VOLUME can issue I/O normally. */
    EnterCriticalSection(&cleanup_lock);
    cleanup_gate_held = TRUE;

    /* Calculate the backing-table capacity required by the larger LUN. */
    old_total_blocks = n_total_blocks;
    old_blocks = (old_disk_size + mem_block_size - 1) / mem_block_size;
    new_blocks = (new_disk_size + mem_block_size - 1) / mem_block_size;
    if (old_total_blocks < old_blocks || new_blocks < old_blocks ||
        new_blocks > (ULONGLONG)((SIZE_T)-1)) {
        error = ERROR_ARITHMETIC_OVERFLOW;
        goto cleanup;
    }
    new_total_blocks = (SIZE_T)new_blocks;
    if (new_total_blocks < old_total_blocks) new_total_blocks = old_total_blocks;

    /* Make the new backing metadata visible before the driver can report the
       larger capacity. If the driver operation fails, retaining an oversized
       zero-filled table is harmless and permits a later retry. */
    EnterCriticalSection(&metadata_lock);
    if (proxy_info.file_size != old_disk_size || n_total_blocks != old_total_blocks) {
        LeaveCriticalSection(&metadata_lock);
        error = ERROR_RETRY;
        goto cleanup;
    }
    if (new_total_blocks > n_total_blocks) {
        if (!resize_prepare_metadata(new_total_blocks, &new_ptr_table,
                &new_pfn, &new_allocated_block)) {
            error = GetLastError() ? GetLastError() : ERROR_NOT_ENOUGH_MEMORY;
            LeaveCriticalSection(&metadata_lock);
            goto cleanup;
        }
        if (physical == 1) {
            ULONG_PTR *old_pfn = pfn;
            _Bool *old_allocated = allocated_block;
            pfn = new_pfn;
            allocated_block = new_allocated_block;
            new_pfn = NULL;
            new_allocated_block = NULL;
            n_total_blocks = new_total_blocks;
            free_nt_region(old_pfn);
            free_nt_region(old_allocated);
        } else {
            void **old_table = ptr_table;
            ptr_table = new_ptr_table;
            new_ptr_table = NULL;
            n_total_blocks = new_total_blocks;
            free_nt_region(old_table);
        }
    }
    MemoryBarrier();
    LeaveCriticalSection(&metadata_lock);

    adapter = open_adapter(port);
    if (adapter == INVALID_HANDLE_VALUE) {
        error = GetLastError() ? GetLastError() : ERROR_DEV_NOT_EXIST;
        goto cleanup;
    }
    extend_size.QuadPart = (LONGLONG)extend_bytes;
    if (!extend_device(NULL, adapter, (DEVICE_NUMBER)n_device, &extend_size)) {
        error = GetLastError() ? GetLastError() : ERROR_GEN_FAILURE;
        goto cleanup;
    }

    /* The driver can now issue I/O in the new LBA range; its metadata table
       has already been expanded. Publish the logical capacity after success. */
    EnterCriticalSection(&metadata_lock);
    proxy_info.file_size = new_disk_size;
    InterlockedExchange64(&telemetry_disk_size, (LONG64)new_disk_size);
    MemoryBarrier();
    LeaveCriticalSection(&metadata_lock);

    /* Driver extension is irreversible. Later errors are partial success and
       must leave the larger LUN and its prepared backing metadata intact. */
    ZeroMemory(&geometry, sizeof geometry);
    if (!DeviceIoControl(disk, IOCTL_DISK_UPDATE_DRIVE_SIZE, NULL, 0,
            &geometry, sizeof geometry, &bytes_returned, NULL)) {
        error = GetLastError();
        goto partial;
    }
    if (!DeviceIoControl(disk, IOCTL_DISK_UPDATE_PROPERTIES, NULL, 0,
            NULL, 0, &bytes_returned, NULL)) {
        error = GetLastError();
        goto partial;
    }

    ZeroMemory(&grow_partition, sizeof grow_partition);
    grow_partition.PartitionNumber = 1;
    grow_partition.BytesToGrow.QuadPart = (LONGLONG)extend_bytes;
    if (!DeviceIoControl(disk, IOCTL_DISK_GROW_PARTITION, &grow_partition,
            sizeof grow_partition, NULL, 0, &bytes_returned, NULL)) {
        error = GetLastError();
        goto partial;
    }
    InterlockedExchange64(&vol_size, (LONG64)new_volume_size);

    target_sectors = (LONGLONG)(new_volume_size / bytes_per_sector);
    if (!DeviceIoControl(volume, FSCTL_EXTEND_VOLUME, &target_sectors,
            sizeof target_sectors, NULL, 0, &bytes_returned, NULL)) {
        error = GetLastError();
        goto partial;
    }

    result = TRUE;
    error = ERROR_SUCCESS;
    goto cleanup;

partial:
    result = FALSE;
    if (error == ERROR_SUCCESS) error = ERROR_GEN_FAILURE;

cleanup:
    free_nt_region(new_ptr_table);
    free_nt_region(new_pfn);
    free_nt_region(new_allocated_block);
    if (adapter != INVALID_HANDLE_VALUE) CloseHandle(adapter);
    if (disk != INVALID_HANDLE_VALUE) CloseHandle(disk);
    if (volume != INVALID_HANDLE_VALUE) CloseHandle(volume);
    if (aimapi) FreeLibrary(aimapi);
    if (cleanup_gate_held) LeaveCriticalSection(&cleanup_lock);
    SetLastError(error);
    return result ? ERROR_SUCCESS : error;
}

static DWORD __stdcall resize_worker(LPVOID lpParam)
{
    DWORD status, error;
    ULONGLONG request_bytes, capacity_before;

    if (!resize_event || !resize_ready_event) return 0;
    if (WaitForSingleObject(resize_ready_event, INFINITE) != WAIT_OBJECT_0) return 0;
    for (;;) {
        if (WaitForSingleObject(resize_event, INFINITE) != WAIT_OBJECT_0) return 0;
        if (!telemetry_view) continue;
        status = InterlockedCompareExchange(&telemetry_view->resize_status,
            AIMTK_RESIZE_STATUS_IN_PROGRESS, AIMTK_RESIZE_STATUS_PENDING);
        if (status != AIMTK_RESIZE_STATUS_PENDING) continue;
        request_bytes = (ULONGLONG)InterlockedCompareExchange64(
            &telemetry_view->resize_request_bytes, 0, 0);
        capacity_before = proxy_info.file_size;
        error = resize_dynamic_disk(request_bytes);
        telemetry_view->resize_error = error;
        MemoryBarrier();
        if (error == ERROR_SUCCESS)
            InterlockedExchange(&telemetry_view->resize_status, AIMTK_RESIZE_STATUS_SUCCEEDED);
        else if (proxy_info.file_size > capacity_before)
            InterlockedExchange(&telemetry_view->resize_status, AIMTK_RESIZE_STATUS_PARTIAL);
        else
            InterlockedExchange(&telemetry_view->resize_status, AIMTK_RESIZE_STATUS_FAILED);
    }
    return 0;
}

static BOOL telemetry_init(void)
{
    PSECURITY_DESCRIPTOR descriptor = NULL;
    SECURITY_ATTRIBUTES attributes = {sizeof attributes, NULL, FALSE};
    WCHAR mapping_name[64], resize_name[80];
    DWORD create_error, owner_pid;
    HANDLE owner_process;
    BOOL result = FALSE;

    AimtkTelemetryMappingName(drive_arg, mapping_name, _countof(mapping_name));
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GR;;;BU)", SDDL_REVISION_1,
            &descriptor, NULL))
        return FALSE;

    attributes.lpSecurityDescriptor = descriptor;
    SetLastError(ERROR_SUCCESS);
    telemetry_mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, &attributes,
        PAGE_READWRITE, 0, sizeof(AIMTK_RAMDISK_TELEMETRY), mapping_name);
    create_error = GetLastError();
    if (!telemetry_mapping) goto cleanup;

    telemetry_view = (AIMTK_RAMDISK_TELEMETRY*)MapViewOfFile(
        telemetry_mapping, FILE_MAP_ALL_ACCESS, 0, 0,
        sizeof(AIMTK_RAMDISK_TELEMETRY));
    if (!telemetry_view) goto cleanup;
    AimtkTelemetryResizeEventName(drive_arg, resize_name, _countof(resize_name));
    resize_event = CreateEventW(&attributes, FALSE, FALSE, resize_name);
    if (!resize_event) goto cleanup;

    /* Never replace telemetry while another RamDyn process still owns it. */
    if (create_error == ERROR_ALREADY_EXISTS) {
        if (telemetry_view->magic != AIMTK_TELEMETRY_MAGIC ||
            telemetry_view->version != AIMTK_TELEMETRY_VERSION)
            goto cleanup;
        owner_pid = telemetry_view->process_id;
        if (owner_pid && owner_pid != GetCurrentProcessId()) {
            owner_process = OpenProcess(SYNCHRONIZE, FALSE, owner_pid);
            if (owner_process) {
                DWORD wait_result = WaitForSingleObject(owner_process, 0);
                CloseHandle(owner_process);
                if (wait_result != WAIT_OBJECT_0) goto cleanup;
            } else if (GetLastError() != ERROR_INVALID_PARAMETER) {
                goto cleanup;
            }
        }
    }

    /* Publish initialization as one seqlock update for any existing reader. */
    InterlockedExchange(&telemetry_view->sequence, 0);
    InterlockedIncrement(&telemetry_view->sequence);
    ZeroMemory((BYTE*)telemetry_view + sizeof(telemetry_view->sequence),
        sizeof(*telemetry_view) - sizeof(telemetry_view->sequence));
    telemetry_view->version = AIMTK_TELEMETRY_VERSION;
    telemetry_view->struct_size = sizeof(*telemetry_view);
    telemetry_view->process_id = GetCurrentProcessId();
    telemetry_view->magic = AIMTK_TELEMETRY_MAGIC;
    MemoryBarrier();
    InterlockedIncrement(&telemetry_view->sequence);
    result = TRUE;

cleanup:
    if (!result && telemetry_view) {
        UnmapViewOfFile(telemetry_view);
        telemetry_view = NULL;
    }
    if (!result && telemetry_mapping) {
        CloseHandle(telemetry_mapping);
        telemetry_mapping = NULL;
    }
    if (!result && resize_event) {
        CloseHandle(resize_event);
        resize_event = NULL;
    }
    if (descriptor) LocalFree(descriptor);
    return result;
}

static DWORD __stdcall telemetry_worker(LPVOID lpParam)
{
    MEMORYSTATUSEX memory_status;
    AIMTK_RAMDISK_TELEMETRY *view = telemetry_view;
    LONG64 allocated;
    ULONGLONG last_read = 0, last_write = 0, last_tick = 0, last_save_tick = 0;
    ULONGLONG read_total, write_total, peak_bytes, max_read_rate, max_write_rate;
    ULONGLONG now, elapsed, read_now, write_now, read_delta, write_delta, rate;

    if (!view) return 0;
    memory_status.dwLength = sizeof memory_status;

    for (;;) {
        InterlockedIncrement(&view->sequence); /* odd: update in progress */
        allocated = telemetry_allocated_blocks() * (LONG64)mem_block_size;
        view->magic = AIMTK_TELEMETRY_MAGIC;
        view->version = AIMTK_TELEMETRY_VERSION;
        view->struct_size = sizeof(*view);
        view->state = InterlockedCompareExchange(&telemetry_state, 0, 0);
        view->process_id = GetCurrentProcessId();
        view->allocation_method = telemetry_allocation_method;
        view->reclamation_method = telemetry_reclamation_method;
        view->memory_block_size = telemetry_memory_block_size;
        view->numa_policy = numa_preferred_node == AIMTK_NUMA_NODE_DEFAULT ? 0 :
                            (numa_preferred_node == AIMTK_NUMA_NODE_AUTO ? 1 : 2);
        view->numa_preferred_node = numa_preferred_node;
        view->disk_size_bytes = (ULONGLONG)InterlockedCompareExchange64(&telemetry_disk_size, 0, 0);
        view->resize_supported = (dynamic_ramdisk &&
            InterlockedCompareExchange(&resize_available, 0, 0) &&
            InterlockedCompareExchange(&resize_ntfs_volume, 0, 0)) ? 1UL : 0UL;
        view->allocated_bytes = allocated > 0 ? (ULONGLONG)allocated : 0;
        view->peak_allocated_bytes = (ULONGLONG)InterlockedCompareExchange64(&peak_allocated_bytes, 0, 0);
        read_now = (ULONGLONG)InterlockedCompareExchange64(&read_bytes_total, 0, 0);
        write_now = (ULONGLONG)InterlockedCompareExchange64(&write_bytes_total, 0, 0);
        view->read_bytes_total = read_now;
        view->write_bytes_total = write_now;
        now = GetTickCount64();
        if (last_tick && now > last_tick) {
            elapsed = now - last_tick;
            read_delta = read_now >= last_read ? read_now - last_read : 0;
            write_delta = write_now >= last_write ? write_now - last_write : 0;
            rate = elapsed ? (read_delta / elapsed) * 1000 + ((read_delta % elapsed) * 1000) / elapsed : 0;
            if (rate > (ULONGLONG)InterlockedCompareExchange64(&lifetime_max_read_rate, 0, 0))
                InterlockedExchange64(&lifetime_max_read_rate, (LONG64)rate);
            rate = elapsed ? (write_delta / elapsed) * 1000 + ((write_delta % elapsed) * 1000) / elapsed : 0;
            if (rate > (ULONGLONG)InterlockedCompareExchange64(&lifetime_max_write_rate, 0, 0))
                InterlockedExchange64(&lifetime_max_write_rate, (LONG64)rate);
        }
        last_read = read_now;
        last_write = write_now;
        last_tick = now;
        read_total = (ULONGLONG)InterlockedCompareExchange64(&lifetime_read_base, 0, 0) + read_now;
        write_total = (ULONGLONG)InterlockedCompareExchange64(&lifetime_write_base, 0, 0) + write_now;
        peak_bytes = max((ULONGLONG)InterlockedCompareExchange64(&lifetime_peak_base, 0, 0),
            (ULONGLONG)InterlockedCompareExchange64(&peak_allocated_bytes, 0, 0));
        max_read_rate = (ULONGLONG)InterlockedCompareExchange64(&lifetime_max_read_rate, 0, 0);
        max_write_rate = (ULONGLONG)InterlockedCompareExchange64(&lifetime_max_write_rate, 0, 0);
        view->lifetime_read_bytes = read_total;
        view->lifetime_write_bytes = write_total;
        view->lifetime_peak_allocated_bytes = peak_bytes;
        view->lifetime_max_read_bytes_per_sec = max_read_rate;
        view->lifetime_max_write_bytes_per_sec = max_write_rate;
        view->lifetime_stats_available = lifetime_stats_available ? 1UL : 0UL;
        view->trim_reclaimed_bytes = (ULONGLONG)InterlockedCompareExchange64(&trim_reclaimed_bytes, 0, 0);
        view->other_released_bytes = (ULONGLONG)InterlockedCompareExchange64(&other_released_bytes, 0, 0);
        view->allocation_failures = (ULONGLONG)InterlockedCompareExchange64(&allocation_failures, 0, 0);
        view->low_memory_warnings = (ULONGLONG)InterlockedCompareExchange64(&low_memory_warnings, 0, 0);
        if (GlobalMemoryStatusEx(&memory_status)) {
            view->system_available_bytes = memory_status.ullAvailPhys;
            view->system_total_bytes = memory_status.ullTotalPhys;
        }
        view->last_update_tick_ms = GetTickCount64();
        MemoryBarrier();
        InterlockedIncrement(&view->sequence); /* even: stable snapshot */
        if (lifetime_stats_available && (!last_save_tick || now - last_save_tick >= 60000)) {
            lifetime_stats_save(read_total, write_total, peak_bytes, max_read_rate, max_write_rate);
            last_save_tick = now;
        }
        Sleep(500);
    }
    return 0;
}

static void mem_read(void *buf, int size, __int64 offset)
{
	EnterCriticalSection(&metadata_lock);
	size_t index = offset >> mem_block_size_shift;
	int current_size;
	int block_offset = offset & mem_block_size_mask;

	telemetry_add_io(FALSE, (DWORD)size);
	do {
		current_size = min(size + block_offset, mem_block_size) - block_offset;
		if (ptr_table[index])
			memcpy(buf, ptr_table[index] + block_offset, current_size);
		else
			ZeroMemory(buf, current_size);
		block_offset = 0;
		buf += current_size;
		index++;
		size -= current_size;
	} while (size > 0);
	LeaveCriticalSection(&metadata_lock);
}

static BOOL AWE_mem_read(void *buf, int size, __int64 offset)
{
	BOOL success = TRUE;
	DWORD error = ERROR_SUCCESS;
	size_t index;
	int current_size;
	int block_offset;

	if (InterlockedCompareExchange(&awe_io_failed, 0, 0)) {
		SetLastError(ERROR_IO_DEVICE);
		return FALSE;
	}
	EnterCriticalSection(&metadata_lock);
	index = offset >> mem_block_size_shift;
	block_offset = offset & mem_block_size_mask;
	telemetry_add_io(FALSE, (DWORD)size);
	do {
		current_size = min(size + block_offset, mem_block_size) - block_offset;
		if (allocated_block[index]) {
			if (!awe_map_pages(n_pages, pfn + index * n_pages)) {
				error = GetLastError();
				success = FALSE;
				break;
			}
			memcpy(buf, virtual_mem_ptr + block_offset, current_size);
		} else
			ZeroMemory(buf, current_size);
		block_offset = 0;
		buf += current_size;
		index++;
		size -= current_size;
	} while (size > 0);
	LeaveCriticalSection(&metadata_lock);
	if (!success) SetLastError(error ? error : ERROR_IO_DEVICE);
	return success;
}


_Bool data_search_sse2(void *ptr, int size)
{
	unsigned char *end_ptr;
	__m128i zero;

	if (!size) return FALSE;
	zero = _mm_setzero_si128();
	end_ptr = ptr + size - sizeof(__m128i);
	if ((unsigned short)_mm_movemask_epi8(_mm_cmpeq_epi8(*(__m128i*)end_ptr, zero)) != 0xffff) return TRUE;
	*end_ptr = 1;
	while ((unsigned short)_mm_movemask_epi8(_mm_cmpeq_epi8(*(__m128i*)ptr, zero)) == 0xffff) ptr += sizeof(__m128i);
	*end_ptr = 0;
	return ptr != end_ptr;
}

__attribute__((__target__("avx")))
_Bool data_search_avx(void *ptr, int size)
{
	unsigned char *end_ptr;
	__m256i one;

	if (!size) return FALSE;
	one = _mm256_set1_epi8(0xff);
	end_ptr = ptr + size - sizeof(__m256i);
	if (!_mm256_testz_si256(*(__m256i*)end_ptr, one)) return TRUE;
	*end_ptr = 1;
	while (_mm256_testz_si256(*(__m256i*)ptr, one)) ptr += sizeof(__m256i);
	*end_ptr = 0;
	return ptr != end_ptr;
}


static BOOL mem_write(void *buf, int size, __int64 offset)
{
	BOOL success = TRUE;
	EnterCriticalSection(&metadata_lock);
	size_t index = offset >> mem_block_size_shift;
	int current_size;
	int block_offset = offset & mem_block_size_mask;
	void *ptr;
	_Bool data;
	MEMORYSTATUSEX mem_stat;

	telemetry_add_io(TRUE, (DWORD)size);
	if (report_offset && !memcmp(buf, clean_buf, 256)) {
		cluster_offset = offset;
		report_offset = FALSE;
	}
	mem_stat.dwLength = sizeof mem_stat;
	do {
		current_size = min(size + block_offset, mem_block_size) - block_offset;
		data = data_search(buf, current_size);
		if ((ptr = ptr_table[index])) {
			if (data)
				memcpy(ptr + block_offset, buf, current_size);
			else if (data_search(ptr, block_offset) || data_search(ptr + block_offset + current_size, mem_block_size - block_offset - current_size))
				ZeroMemory(ptr + block_offset, current_size);
			else {
				free_virtual_block(ptr);
				ptr_table[index] = NULL;
				InterlockedDecrement64(&n_block);
				InterlockedExchangeAdd64(&other_released_bytes, (LONG64)mem_block_size);
			}
		}
		else if (data) {
alloc_virtual:
			GlobalMemoryStatusEx(&mem_stat);
			if (mem_stat.ullAvailPageFile < MINIMAL_MEM) disp_err_mem(LOW_MEM);
			ptr_table[index] = allocate_virtual_block(mem_block_size);
			if (ptr_table[index]) {
				memcpy(ptr_table[index] + block_offset, buf, current_size);
				InterlockedIncrement64(&n_block);
				telemetry_update_peak();
			} else {
				InterlockedIncrement64(&allocation_failures);
				disp_err_mem(ALLOC_ERR);
				if (msg_resp == IDRETRY) goto alloc_virtual;
				success = FALSE;
				break;
			}
		}
		block_offset = 0;
		buf += current_size;
		index++;
		size -= current_size;
	} while (size > 0);
	LeaveCriticalSection(&metadata_lock);
	return success;
}

static BOOL AWE_mem_write(void *buf, int size, __int64 offset)
{
	BOOL success = TRUE;
	DWORD error = ERROR_SUCCESS;
	size_t index;
	int current_size;
	int block_offset;
	_Bool data;
	ULONG_PTR allocated_pages, *pfn_ptr;
	MEMORYSTATUSEX mem_stat;

	if (InterlockedCompareExchange(&awe_io_failed, 0, 0)) {
		SetLastError(ERROR_IO_DEVICE);
		return FALSE;
	}
	EnterCriticalSection(&metadata_lock);
	index = offset >> mem_block_size_shift;
	block_offset = offset & mem_block_size_mask;
	telemetry_add_io(TRUE, (DWORD)size);
	if (report_offset && !memcmp(buf, clean_buf, 256)) {
		cluster_offset = offset;
		report_offset = FALSE;
	}
	mem_stat.dwLength = sizeof mem_stat;
	do {
		current_size = min(size + block_offset, mem_block_size) - block_offset;
		data = data_search(buf, current_size);
		if (allocated_block[index]) {
			if (!awe_map_pages(n_pages, pfn + index * n_pages)) {
				error = GetLastError();
				success = FALSE;
				break;
			}
			if (data)
				memcpy(virtual_mem_ptr + block_offset, buf, current_size);
			else if (data_search(virtual_mem_ptr, block_offset) || data_search(virtual_mem_ptr + block_offset + current_size, mem_block_size - block_offset - current_size))
				ZeroMemory(virtual_mem_ptr + block_offset, current_size);
			else {
				allocated_pages = n_pages;
				if (!awe_free_pages(&allocated_pages, pfn + index * n_pages)) {
					error = GetLastError();
					success = FALSE;
					break;
				}
				allocated_block[index] = FALSE;
				InterlockedDecrement64(&n_block);
				InterlockedExchangeAdd64(&other_released_bytes, (LONG64)mem_block_size);
			}
		}
		else if (data) {
alloc_AWE:
			GlobalMemoryStatusEx(&mem_stat);
			if (mem_stat.ullAvailPageFile < MINIMAL_MEM) disp_err_mem(LOW_MEM);
			allocated_pages = n_pages;
			pfn_ptr = pfn + index * n_pages;
			if (!allocate_awe_pages(&allocated_pages, pfn_ptr)) {
				if (InterlockedCompareExchange(&awe_io_failed, 0, 0)) {
					error = GetLastError();
					success = FALSE;
					break;
				}
				InterlockedIncrement64(&allocation_failures);
				disp_err_mem(AWE_ERR1);
				if (msg_resp == IDRETRY) goto alloc_AWE;
				success = FALSE;
				break;
			} else if (allocated_pages != n_pages) {
				if (allocated_pages && !awe_free_pages(&allocated_pages, pfn_ptr)) {
					error = GetLastError();
					success = FALSE;
					break;
				}
				InterlockedIncrement64(&allocation_failures);
				disp_err_mem(AWE_ERR2);
				if (msg_resp == IDRETRY) goto alloc_AWE;
				success = FALSE;
				break;
			} else {
				if (!awe_map_pages(n_pages, pfn_ptr)) {
					error = GetLastError();
					awe_free_pages(&allocated_pages, pfn_ptr);
					success = FALSE;
					break;
				}
				memcpy(virtual_mem_ptr + block_offset, buf, current_size);
				allocated_block[index] = TRUE;
				InterlockedIncrement64(&n_block);
				telemetry_update_peak();
			}
		}
		block_offset = 0;
		buf += current_size;
		index++;
		size -= current_size;
	} while (size > 0);
	LeaveCriticalSection(&metadata_lock);
	if (!success) SetLastError(error ? error : ERROR_IO_DEVICE);
	return success;
}


static void trim_process(DEVICE_DATA_SET_RANGE *range, int n)
{
	EnterCriticalSection(&metadata_lock);
	size_t index;
	int current_size, block_offset;
	__int64 size;
	void *ptr;

	while (n) {
		index = range->StartingOffset >> mem_block_size_shift;
		block_offset = range->StartingOffset & mem_block_size_mask;
		for (size = range->LengthInBytes; size > 0; size -= current_size) {
			current_size = min(size + block_offset, (__int64)mem_block_size) - block_offset;
			if ((ptr = ptr_table[index])) {
				if (data_search(ptr, block_offset) || data_search(ptr + block_offset + current_size, mem_block_size - block_offset - current_size))
					ZeroMemory(ptr + block_offset, current_size);
				else {
					free_virtual_block(ptr);
					ptr_table[index] = NULL;
					InterlockedDecrement64(&n_block);
					InterlockedExchangeAdd64(&trim_reclaimed_bytes, (LONG64)mem_block_size);
				}
			}
			block_offset = 0;
			index++;
		}
		range++;
		n--;
	}
	LeaveCriticalSection(&metadata_lock);
}

static BOOL AWE_trim_process(DEVICE_DATA_SET_RANGE *range, int n)
{
	BOOL success = TRUE;
	DWORD error = ERROR_SUCCESS;
	size_t index;
	int current_size, block_offset;
	__int64 size;
	ULONG_PTR allocated_pages;

	if (InterlockedCompareExchange(&awe_io_failed, 0, 0)) {
		SetLastError(ERROR_IO_DEVICE);
		return FALSE;
	}
	EnterCriticalSection(&metadata_lock);
	while (n) {
		index = range->StartingOffset >> mem_block_size_shift;
		block_offset = range->StartingOffset & mem_block_size_mask;
		for (size = range->LengthInBytes; size > 0; size -= current_size) {
			current_size = min(size + block_offset, (__int64)mem_block_size) - block_offset;
			if (allocated_block[index]) {
				if (!awe_map_pages(n_pages, pfn + index * n_pages)) {
					error = GetLastError();
					success = FALSE;
					break;
				}
				if (data_search(virtual_mem_ptr, block_offset) || data_search(virtual_mem_ptr + block_offset + current_size, mem_block_size - block_offset - current_size))
					ZeroMemory(virtual_mem_ptr + block_offset, current_size);
				else {
					allocated_pages = n_pages;
					if (!awe_free_pages(&allocated_pages, pfn + index * n_pages)) {
						error = GetLastError();
						success = FALSE;
						break;
					}
					allocated_block[index] = FALSE;
					InterlockedDecrement64(&n_block);
					InterlockedExchangeAdd64(&trim_reclaimed_bytes, (LONG64)mem_block_size);
				}
			}
			block_offset = 0;
			index++;
		}
		if (!success) break;
		range++;
		n--;
	}
	LeaveCriticalSection(&metadata_lock);
	if (!success) SetLastError(error ? error : ERROR_IO_DEVICE);
	return success;
}


static BOOL resolve_volume_mount_path(LPCWSTR mount_path, LPWSTR volume_path, SIZE_T volume_path_chars)
{
	WCHAR mount_root[MAX_PATH + 1];
	SIZE_T mount_length, volume_length;

	if (!mount_path || !*mount_path || !volume_path || !volume_path_chars ||
		volume_path_chars > 0xFFFFFFFFUL) {
		SetLastError(ERROR_INVALID_PARAMETER);
		return FALSE;
	}
	mount_length = lstrlenW(mount_path);
	if (mount_length >= _countof(mount_root)) {
		SetLastError(ERROR_FILENAME_EXCED_RANGE);
		return FALSE;
	}
	CopyMemory(mount_root, mount_path, (mount_length + 1) * sizeof(WCHAR));
	if (mount_root[mount_length - 1] != L'\\') {
		if (mount_length + 1 >= _countof(mount_root)) {
			SetLastError(ERROR_FILENAME_EXCED_RANGE);
			return FALSE;
		}
		mount_root[mount_length++] = L'\\';
		mount_root[mount_length] = 0;
	}
	volume_path[0] = 0;
	if (!GetVolumeNameForVolumeMountPointW(mount_root, volume_path, (DWORD)volume_path_chars))
		return FALSE;

	volume_length = lstrlenW(volume_path);
	if (volume_length >= volume_path_chars || volume_length < 11 ||
		_wcsnicmp(volume_path, L"\\\\?\\Volume{", 11)) {
		volume_path[0] = 0;
		SetLastError(ERROR_INVALID_DATA);
		return FALSE;
	}
	if (volume_path[volume_length - 1] == L'\\')
		volume_path[volume_length - 1] = 0;
	return TRUE;
}


static DWORD __stdcall mem_clean(LPVOID lpParam)
{
	__int64 prev_diff = 0, new_diff;
	ULONGLONG free_bytes, total_bytes;
	WCHAR path_letter[] = L"\\\\.\\ :";
	WCHAR file_name[MAX_PATH + 20], volume_path[MAX_PATH + 1], *mount_point;
	HANDLE h_vol;
	IO_STATUS_BLOCK iosb;
	FILE_FS_SIZE_INFORMATION size_inf;
	USHORT compress = COMPRESSION_FORMAT_NONE;
	MOVE_FILE_DATA mfd;
	DWORD cluster_size, clean_block_size, dw;
	ssize_t current_mem_block, mem_block_count, n_clean_block, buf_size;
	SIZE_T alloc_size;
	int i, j;
	__int64 bit_pos, remain_cluster;
	BYTE pass;
	_Bool not_timer, dir_mount_point;

	file_name[_countof(file_name) - 1] = 0;
	if ((dir_mount_point = *(long*)(drive_arg + 1) != ':'))
		mount_point = volume_path;
	else {
		path_letter[4] = drive_arg[0];
		mount_point = path_letter;
	}

	for (;;) {
		if ((not_timer = NtWaitForSingleObject(h_event, FALSE, &clean_timer) == STATUS_SUCCESS)) {
			EnterCriticalSection(&cleanup_lock);
			goto flush_vol;
		}

		// check ramdisk activity
		for (;;) {
			InterlockedExchange64(&data_amount, 0);
			Sleep(1000);
			EnterCriticalSection(&cleanup_lock);
flush_vol:
			if (dir_mount_point && !resolve_volume_mount_path(drive_arg, volume_path, _countof(volume_path))) {
				h_vol = INVALID_HANDLE_VALUE;
				goto close_vol_handle;
			}
			h_vol = CreateFileW(mount_point, GENERIC_READ | GENERIC_WRITE,
				FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING, NULL);
			if (h_vol == INVALID_HANDLE_VALUE) goto close_vol_handle;
			FlushFileBuffers(h_vol);
			if (not_timer || InterlockedCompareExchange64(&data_amount, 0, 0) < (LONG64)max_activity) break;
			NtClose(h_vol);
			LeaveCriticalSection(&cleanup_lock);
		}

		// check whether the space between used bytes and allocated blocks has increased
		if (NtQueryVolumeInformationFile(h_vol, &iosb, &size_inf, sizeof size_inf, FileFsSizeInformation) != STATUS_SUCCESS) goto close_vol_handle;
		cluster_size = size_inf.BytesPerSector * size_inf.SectorsPerAllocationUnit;
		if (not_timer) goto cleanup;

		total_bytes = size_inf.TotalAllocationUnits.QuadPart * cluster_size;
		free_bytes = size_inf.AvailableAllocationUnits.QuadPart * cluster_size;

		new_diff = (__int64)telemetry_allocated_blocks() * mem_block_size - (total_bytes - free_bytes);
		if (new_diff - prev_diff < (__int64)(total_bytes * clean_ratio / 1000)) goto close_vol_handle;

cleanup:
		for (i = 0;; i++) {
			_snwprintf(file_name, _countof(file_name) - 1, L"%s\\CLEAN%u", drive_arg, i);
			mfd.FileHandle = CreateFile(file_name, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_NEW,
										FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_NO_BUFFERING | FILE_FLAG_WRITE_THROUGH, NULL);
			if (mfd.FileHandle != INVALID_HANDLE_VALUE) break;
			if (GetLastError() != ERROR_FILE_EXISTS) goto close_vol_handle;
		}
		NtFsControlFile(mfd.FileHandle, NULL, NULL, NULL, &iosb, FSCTL_SET_COMPRESSION, &compress, sizeof compress, NULL, 0);

		clean_block_size = max(mem_block_size, cluster_size);
		buf_size = (vol_size / cluster_size) / 8 + 17;
		if (clean_block_size > buf_size) buf_size = clean_block_size;
		clean_buf = NULL;
		alloc_size = buf_size;
		if (NtAllocateVirtualMemory(NtCurrentProcess(), (void**)&clean_buf, 0, &alloc_size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE) != STATUS_SUCCESS) goto close_handles;
		if (!RtlGenRandom(clean_buf, 256)) goto free_buf;
		report_offset = TRUE;
		if (!WriteFile(mfd.FileHandle, clean_buf, 4096, &dw, NULL)) goto free_buf;
		if (report_offset) {
			report_offset = FALSE;
			goto free_buf;
		}
		mfd.StartingVcn.QuadPart = 0;
		if (NtFsControlFile(mfd.FileHandle, NULL, NULL, NULL, &iosb, FSCTL_GET_RETRIEVAL_POINTERS, &mfd.StartingVcn, sizeof mfd.StartingVcn, clean_buf, 256) != STATUS_SUCCESS) goto free_buf;
		cluster_offset -= ((RETRIEVAL_POINTERS_BUFFER*)clean_buf)->Extents[0].Lcn.QuadPart * cluster_size;

		ZeroMemory(clean_buf, 256);
		SetFilePointerEx(mfd.FileHandle, (LARGE_INTEGER)0LL, NULL, FILE_BEGIN);
		if (!WriteFile(mfd.FileHandle, clean_buf, clean_block_size, &dw, NULL)) goto free_buf;

		mem_block_count = clean_block_size / mem_block_size;
		for (pass = 0; pass < 2; pass++) {
			mfd.ClusterCount = clean_block_size / cluster_size;
			n_clean_block = (cluster_offset + clean_block_size - 1) / clean_block_size;
			current_mem_block = n_clean_block * mem_block_count;
			mfd.StartingLcn.QuadPart = n_clean_block * mfd.ClusterCount - cluster_offset / cluster_size;
			NtFsControlFile(h_vol, NULL, NULL, NULL, &iosb, FSCTL_GET_VOLUME_BITMAP, &mfd.StartingVcn, sizeof mfd.StartingVcn, clean_buf, buf_size);
			for (;;) {
				i = 0; do {
					BOOL metadata_allocated = FALSE;
					EnterCriticalSection(&metadata_lock);
					if (current_mem_block + i >= 0 && (SIZE_T)(current_mem_block + i) < n_total_blocks)
						metadata_allocated = physical == 1 ? allocated_block[current_mem_block + i] : ptr_table[current_mem_block + i] != NULL;
					LeaveCriticalSection(&metadata_lock);
					if (metadata_allocated) {
						for (j = 0;;) {
							bit_pos = mfd.StartingLcn.QuadPart + j;
							if (clean_buf->Buffer[bit_pos >> 3] & (1 << (bit_pos & 7))) break;
							if (++j < mfd.ClusterCount) continue;
							NtFsControlFile(h_vol, NULL, NULL, NULL, &iosb, FSCTL_MOVE_FILE, &mfd, sizeof mfd, NULL, 0);
							break;
						}
						break;
					}
				} while (++i < mem_block_count);
				current_mem_block += mem_block_count;
				mfd.StartingLcn.QuadPart += mfd.ClusterCount;
				remain_cluster = clean_buf->BitmapSize.QuadPart - mfd.StartingLcn.QuadPart;
				if (remain_cluster >= mfd.ClusterCount) continue;
				if (!remain_cluster) break;
				mfd.ClusterCount = remain_cluster;
			}
		}

		// retrieve the new difference between used bytes and allocated blocks
		NtClose(mfd.FileHandle);
		alloc_size = 0;
		NtFreeVirtualMemory(NtCurrentProcess(), (void**)&clean_buf, &alloc_size, MEM_RELEASE);
		if (NtQueryVolumeInformationFile(h_vol, &iosb, &size_inf, sizeof size_inf, FileFsSizeInformation) != STATUS_SUCCESS) goto close_vol_handle;
		cluster_size = size_inf.BytesPerSector * size_inf.SectorsPerAllocationUnit;
		prev_diff = (__int64)telemetry_allocated_blocks() * mem_block_size - (size_inf.TotalAllocationUnits.QuadPart - size_inf.AvailableAllocationUnits.QuadPart) * cluster_size;
		goto close_vol_handle;

free_buf:
		alloc_size = 0;
		NtFreeVirtualMemory(NtCurrentProcess(), (void**)&clean_buf, &alloc_size, MEM_RELEASE);
close_handles:
		NtClose(mfd.FileHandle);
close_vol_handle:
		if (h_vol != INVALID_HANDLE_VALUE) NtClose(h_vol);
		LeaveCriticalSection(&cleanup_lock);
	}
	return 0;
}


static int do_comm()
{
	HANDLE shm_request_event, shm_response_event;
	unsigned char *shm_view, *main_buf;
	struct {unsigned char request_code, pad[7]; ULONGLONG offset; ULONGLONG length;} *req_block;
	struct {unsigned char errorno, pad[7]; ULONGLONG length;} *resp_block;
	struct {unsigned char request_code, pad[7]; unsigned int length;} *trim_block;
	HANDLE hFileMap;
	ULARGE_INTEGER map_size;
	WCHAR objname[40], *objname_ptr;
	SIZE_T min_working_set, max_working_set, alloc_size;
	DWORD size_read, data_size;
	__int64 offset = 0;
	MEMORYSTATUSEX mem_stat;
	int remain_in_buf, current_size, block_offset;
	ULONGLONG remain_to_read;
	size_t index;
	void *buf;
	ULONG_PTR allocated_pages, *pfn_ptr;
	BOOL io_success;
	LARGE_INTEGER t;

	if (telemetry_view) CreateThread(NULL, 0, telemetry_worker, NULL, 0, NULL);

	_snwprintf(proxy_name, _countof(proxy_name), L"RamDyn%llx", _rdtsc());
	objname_ptr = objname + _snwprintf(objname, _countof(objname), L"Global\\%s", proxy_name);

	map_size.QuadPart = DEF_BUFFER_SIZE + IMDPROXY_HEADER_SIZE;

	if (!(hFileMap = CreateFileMapping(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE | SEC_COMMIT, map_size.HighPart, map_size.LowPart, objname)) ||
		!(shm_view = MapViewOfFile(hFileMap, FILE_MAP_WRITE, 0, 0, 0))) {
		InterlockedExchange(&telemetry_state, AIMTK_TELEMETRY_STATE_FAILED);
		return 1;
	}

	if (physical) {
		GetProcessWorkingSetSize(current_process, &min_working_set, &max_working_set);
		min_working_set += DEF_BUFFER_SIZE + IMDPROXY_HEADER_SIZE;
		max_working_set += DEF_BUFFER_SIZE + IMDPROXY_HEADER_SIZE;
		SetProcessWorkingSetSize(current_process, min_working_set, max_working_set);
		VirtualLock(shm_view, DEF_BUFFER_SIZE + IMDPROXY_HEADER_SIZE);
	}

	main_buf = shm_view + IMDPROXY_HEADER_SIZE;
	req_block = (void*)shm_view;
	resp_block = (void*)shm_view;
	trim_block = (void*)shm_view;

	// load of image file
	if (h_image != INVALID_HANDLE_VALUE) {
		mem_stat.dwLength = sizeof mem_stat;
		remain_to_read = proxy_info.file_size;
		while (remain_to_read > 0) {
			size_read = min(remain_to_read, DEF_BUFFER_SIZE);
			if (!(ReadFile(h_image, main_buf, size_read, &data_size, NULL) && data_size == size_read)) {
				disp_message(L"Error while reading %s.", image_file_name, MB_OK | MB_ICONERROR);
				break;
			}
			buf = main_buf;
			remain_in_buf = size_read;
			index = offset >> mem_block_size_shift;
			block_offset = offset & mem_block_size_mask;
			do {
				current_size = min(remain_in_buf + block_offset, mem_block_size) - block_offset;
				if (data_search(buf, current_size)) {
					if (physical == 1) {
						if (allocated_block[index]) {
							if (!awe_map_pages(n_pages, pfn + index * n_pages)) {
								MessageBoxW(NULL, L"RamDyn could not map an AWE image block. The image will not be mounted.", L"RamDyn", MB_OK | MB_ICONERROR);
								ExitProcess(ERROR_IO_DEVICE);
							}
							memcpy(virtual_mem_ptr + block_offset, buf, current_size);
						}
						else {
img_alloc_AWE:
							GlobalMemoryStatusEx(&mem_stat);
							if (mem_stat.ullAvailPageFile < MINIMAL_MEM) disp_err_mem(LOW_MEM);
							allocated_pages = n_pages;
							pfn_ptr = pfn + index * n_pages;
							if (!allocate_awe_pages(&allocated_pages, pfn_ptr)) {
								if (InterlockedCompareExchange(&awe_io_failed, 0, 0)) {
									MessageBoxW(NULL, L"RamDyn could not safely release partially allocated AWE pages. The image will not be mounted.", L"RamDyn", MB_OK | MB_ICONERROR);
									ExitProcess(ERROR_IO_DEVICE);
								}
								InterlockedIncrement64(&allocation_failures);
								disp_err_mem(AWE_ERR1);
								if (msg_resp == IDRETRY) goto img_alloc_AWE;
								MessageBoxW(NULL, L"RamDyn could not allocate AWE memory for the image. The image will not be mounted.", L"RamDyn", MB_OK | MB_ICONERROR);
								ExitProcess(ERROR_NOT_ENOUGH_MEMORY);
							} else if (allocated_pages != n_pages) {
								if (allocated_pages && !awe_free_pages(&allocated_pages, pfn_ptr)) {
									MessageBoxW(NULL, L"RamDyn could not release a partial AWE allocation. The image will not be mounted.", L"RamDyn", MB_OK | MB_ICONERROR);
									ExitProcess(ERROR_IO_DEVICE);
								}
								InterlockedIncrement64(&allocation_failures);
								disp_err_mem(AWE_ERR2);
								if (msg_resp == IDRETRY) goto img_alloc_AWE;
								MessageBoxW(NULL, L"RamDyn could not allocate the requested AWE pages. The image will not be mounted.", L"RamDyn", MB_OK | MB_ICONERROR);
								ExitProcess(ERROR_NOT_ENOUGH_MEMORY);
							} else {
								if (!awe_map_pages(n_pages, pfn_ptr)) {
									DWORD map_error = GetLastError();
									awe_free_pages(&allocated_pages, pfn_ptr);
									MessageBoxW(NULL, L"RamDyn could not map newly allocated AWE pages. The image will not be mounted.", L"RamDyn", MB_OK | MB_ICONERROR);
									ExitProcess(map_error ? map_error : ERROR_IO_DEVICE);
								}
								memcpy(virtual_mem_ptr + block_offset, buf, current_size);
								allocated_block[index] = TRUE;
								InterlockedIncrement64(&n_block);
				telemetry_update_peak();
							}
						}
					} else {
						if (ptr_table[index])
							memcpy(ptr_table[index] + block_offset, buf, current_size);
						else {
img_alloc_virtual:
							GlobalMemoryStatusEx(&mem_stat);
							if (mem_stat.ullAvailPageFile < MINIMAL_MEM) disp_err_mem(LOW_MEM);
							ptr_table[index] = allocate_virtual_block(mem_block_size);
							if (ptr_table[index]) {
								memcpy(ptr_table[index] + block_offset, buf, current_size);
								InterlockedIncrement64(&n_block);
				telemetry_update_peak();
							} else {
								InterlockedIncrement64(&allocation_failures);
								disp_err_mem(ALLOC_ERR);
								if (msg_resp == IDRETRY) goto img_alloc_virtual;
								MessageBoxW(NULL, L"RamDyn could not allocate backing memory for the image. The image will not be mounted.", L"RamDyn", MB_OK | MB_ICONERROR);
								ExitProcess(ERROR_NOT_ENOUGH_MEMORY);
							}
						}
					}
				}
				block_offset = 0;
				buf += current_size;
				index++;
				remain_in_buf -= current_size;
			} while (remain_in_buf > 0);
			offset += DEF_BUFFER_SIZE;
			remain_to_read -= size_read;
		}
		NtClose(h_image);
	}

	wcscpy(objname_ptr, L"_Request");
	if (!(shm_request_event = CreateEvent(NULL, FALSE, FALSE, objname)) || GetLastError() == ERROR_ALREADY_EXISTS) {
		InterlockedExchange(&telemetry_state, AIMTK_TELEMETRY_STATE_FAILED);
		return 1;
	}
	wcscpy(objname_ptr, L"_Response");
	if (!(shm_response_event = CreateEvent(NULL, FALSE, FALSE, objname))) {
		InterlockedExchange(&telemetry_state, AIMTK_TELEMETRY_STATE_FAILED);
		return 1;
	}

	if (resize_event) {
		HANDLE resize_thread;
		resize_ready_event = CreateEvent(NULL, TRUE, FALSE, NULL);
		if (resize_ready_event) {
			resize_thread = CreateThread(NULL, 0, resize_worker, NULL, 0, NULL);
			if (resize_thread) {
				InterlockedExchange(&resize_available, TRUE);
				CloseHandle(resize_thread);
			} else {
				CloseHandle(resize_ready_event);
				resize_ready_event = NULL;
			}
		}
	}
	CreateThread(NULL, 0, Mount, NULL, 0, NULL);

	t.QuadPart = -100000000;
	if (NtWaitForSingleObject(shm_request_event, FALSE, &t) != STATUS_SUCCESS || req_block->request_code != IMDPROXY_REQ_INFO) {
		InterlockedExchange(&telemetry_state, AIMTK_TELEMETRY_STATE_FAILED);
		return 1;
	}

	proxy_info.req_alignment = 1;
	memcpy(shm_view, &proxy_info, sizeof proxy_info);

	if (physical == 1)
		for (;;) {
			NtSignalAndWaitForSingleObject(shm_response_event, shm_request_event, FALSE, NULL);
			io_success = TRUE;

			if (req_block->request_code == IMDPROXY_REQ_READ)
				io_success = AWE_mem_read(main_buf, req_block->length, req_block->offset);
			else if (req_block->request_code == IMDPROXY_REQ_WRITE)
				io_success = AWE_mem_write(main_buf, req_block->length, req_block->offset);
			else if (req_block->request_code == IMDPROXY_REQ_UNMAP)
				io_success = AWE_trim_process((DEVICE_DATA_SET_RANGE*)main_buf, trim_block->length / sizeof(DEVICE_DATA_SET_RANGE));
			else {
				InterlockedExchange(&telemetry_state, AIMTK_TELEMETRY_STATE_FAILED);
				return 0;
			}

			resp_block->errorno = io_success ? 0 : 1;
			ZeroMemory(resp_block->pad, sizeof(resp_block->pad));
			if (req_block->request_code != IMDPROXY_REQ_UNMAP)
				resp_block->length = io_success ? req_block->length : 0;
		}
	else
		for (;;) {
			NtSignalAndWaitForSingleObject(shm_response_event, shm_request_event, FALSE, NULL);
			io_success = TRUE;

			if (req_block->request_code == IMDPROXY_REQ_READ)
				mem_read(main_buf, req_block->length, req_block->offset);
			else if (req_block->request_code == IMDPROXY_REQ_WRITE)
				io_success = mem_write(main_buf, req_block->length, req_block->offset);
			else if (req_block->request_code == IMDPROXY_REQ_UNMAP)
				trim_process((DEVICE_DATA_SET_RANGE*)main_buf, trim_block->length / sizeof(DEVICE_DATA_SET_RANGE));
			else {
				InterlockedExchange(&telemetry_state, AIMTK_TELEMETRY_STATE_FAILED);
				return 0;
			}

			resp_block->errorno = io_success ? 0 : 1;
			ZeroMemory(resp_block->pad, sizeof(resp_block->pad));
			if (req_block->request_code != IMDPROXY_REQ_UNMAP)
				resp_block->length = io_success ? req_block->length : 0;
		}
}

#pragma GCC optimize "Os"

static unsigned int crc32(void *message, int size) {
	unsigned int i, j, crc = 0xffffffff;

	for (i = 0; i < size; i++) {
		crc ^= ((char*)message)[i];
		for (j = 8; j > 0; j--)
			crc = (crc >> 1) ^ (0xedb88320 & -(crc & 1));
	}
	return ~crc;
}

static DWORD __stdcall Mount(LPVOID lpParam)
{
	HANDLE h_aimapi, h, h_ffv, h_vol;
	DWORD dw, n_disk = -1, flags, s;
	BYTE port = IMSCSI_ANY_PORT_NUMBER;
	STORAGE_DEVICE_NUMBER storage_number;
	HANDLE (WINAPI *open_disk_ex)(DEVICE_NUMBER, LPBYTE, PSTORAGE_DEVICE_NUMBER);
	ULONGLONG size_byte;
	BOOL vol_ok = FALSE;
	DRIVE_LAYOUT_INFORMATION drv_layout = {1};
	VOLUME_DISK_EXTENTS disk_extent;
	SET_DISK_ATTRIBUTES disk_attrib = {sizeof(SET_DISK_ATTRIBUTES)};
	WCHAR vol[MAX_PATH + 1], path[MAX_PATH + 4];
	STARTUPINFO si = {sizeof si};
	PROCESS_INFORMATION pi;
	int i;

	h_aimapi = LoadLibraryA("aimapi.dll");
	ImScsiCreateDevice = (void*)GetProcAddress(h_aimapi, "ImScsiCreateDevice");
	ImScsiOpenDiskByDeviceNumber = (void*)GetProcAddress(h_aimapi, "ImScsiOpenDiskByDeviceNumber");
	ImScsiRescanScsiAdapter = (void*)GetProcAddress(h_aimapi, "ImScsiRescanScsiAdapter");
	open_disk_ex = (void*)GetProcAddress(h_aimapi, "ImScsiOpenDiskByDeviceNumberEx");
	for (i = 0; i < 20; i++) {
		n_device = IMSCSI_AUTO_DEVICE_NUMBER;
		size_byte = proxy_info.file_size;
		s = sector_size;
		flags = IMSCSI_DEVICE_TYPE_HD | IMSCSI_TYPE_PROXY | IMSCSI_PROXY_TYPE_SHM;
		if (rem) flags |= IMSCSI_OPTION_REMOVABLE;
		if (ImScsiCreateDevice(NULL, INVALID_HANDLE_VALUE, (DEVICE_NUMBER*)&n_device, (LARGE_INTEGER*)&size_byte, &s, NULL, &flags, proxy_name, FALSE, NULL, FALSE)) goto create_ok;
		Sleep(500);
	}
	disp_message(L"RamDyn: disk cannot be created (%s)", drive_arg, MB_OK | MB_ICONERROR);
	InterlockedExchange(&telemetry_state, AIMTK_TELEMETRY_STATE_FAILED);
	return 1;
create_ok:
	if (open_disk_ex) {
		while ((h = open_disk_ex((DEVICE_NUMBER)n_device, &port, &storage_number)) == INVALID_HANDLE_VALUE) {
			Sleep(200); ImScsiRescanScsiAdapter(); port = IMSCSI_ANY_PORT_NUMBER;
		}
		n_disk = storage_number.DeviceNumber;
		physical_disk_number = n_disk;
	} else {
		while ((h = (HANDLE)ImScsiOpenDiskByDeviceNumber((DEVICE_NUMBER)n_device, IMSCSI_ANY_PORT_NUMBER, &n_disk)) == INVALID_HANDLE_VALUE) {
			Sleep(200); ImScsiRescanScsiAdapter();
		}
	}
	FreeLibrary(h_aimapi);
	disk_attrib.AttributesMask = DISK_ATTRIBUTE_OFFLINE | DISK_ATTRIBUTE_READ_ONLY;
	DeviceIoControl(h, IOCTL_DISK_SET_DISK_ATTRIBUTES, &disk_attrib, sizeof disk_attrib, NULL, 0, &dw, NULL);
	if (h_image == INVALID_HANDLE_VALUE) {
		drv_layout.Signature = crc32(drive_arg, wcslen(drive_arg) * sizeof(WCHAR));
		drv_layout.PartitionEntry[0].StartingOffset.QuadPart = MBR_SPACE;
		drv_layout.PartitionEntry[0].PartitionLength.QuadPart = vol_size;
		drv_layout.PartitionEntry[0].PartitionNumber = 1;
		drv_layout.PartitionEntry[0].PartitionType = PARTITION_IFS;
		drv_layout.PartitionEntry[0].BootIndicator = TRUE;
		drv_layout.PartitionEntry[0].RecognizedPartition = TRUE;
		drv_layout.PartitionEntry[0].RewritePartition = TRUE;
		DeviceIoControl(h, IOCTL_DISK_SET_DRIVE_LAYOUT, &drv_layout, sizeof drv_layout, NULL, 0, &dw, NULL);
		DeviceIoControl(h, IOCTL_DISK_UPDATE_PROPERTIES, NULL, 0, NULL, 0, &dw, NULL);
	}
	DeviceIoControl(h, IOCTL_DISK_ARE_VOLUMES_READY, NULL, 0, NULL, 0, &dw, NULL);
	CloseHandle(h);
	for (i = 0; i < 600; i++) {
		if ((h_ffv = FindFirstVolume(vol, _countof(vol))) != INVALID_HANDLE_VALUE) {
			do {
				vol[48] = 0;
				if ((h_vol = CreateFile(vol, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL)) != INVALID_HANDLE_VALUE) {
					if (DeviceIoControl(h_vol, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, NULL, 0, &disk_extent, sizeof disk_extent, &dw, NULL) && disk_extent.Extents[0].DiskNumber == n_disk) {
						vol[48] = '\\';
						if (GetVolumePathNamesForVolumeName(vol, path, _countof(path), &dw))
							DeleteVolumeMountPoint(path);
						DeviceIoControl(h_vol, IOCTL_VOLUME_ONLINE, NULL, 0, NULL, 0, &dw, NULL);
						CloseHandle(h_vol);
						FindVolumeClose(h_ffv);
						goto format;
					}
					CloseHandle(h_vol);
				}
			} while ((vol_ok = FindNextVolume(h_ffv, vol, _countof(vol))));
			FindVolumeClose(h_ffv);
		}
		Sleep(100);
		if (i % 80 == 79) ImScsiRescanScsiAdapter();
	}
	disp_message(L"RamDyn: cannot find volume (%s)", drive_arg, MB_OK | MB_ICONERROR);
	InterlockedExchange(&telemetry_state, AIMTK_TELEMETRY_STATE_FAILED);
	return 1;

format:
	if (wcslen(vol) >= 49) {
		vol[48] = 0;
		lstrcpynW(volume_guid_path, vol, _countof(volume_guid_path));
	}
	if (h_image != INVALID_HANDLE_VALUE)
		vol_size = disk_extent.Extents[0].ExtentLength.QuadPart;
	else if (format_param[0] && !GetVolumeInformation(vol, NULL, 0, NULL, NULL, NULL, NULL, 0)) {
		vol[48] = 0;
		_snwprintf(path, _countof(path), L"format.com %s %99s /q /y", vol, format_param);
		if (CreateProcess(NULL, path, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
			WaitForSingleObject(pi.hProcess, INFINITE);
			CloseHandle(pi.hProcess);
			CloseHandle(pi.hThread);
		}
	}
	_snwprintf(path, _countof(path), L"%s\\", drive_arg);
	vol[48] = '\\';
	if (SetVolumeMountPoint(path, vol) || GetVolumeInformation(path, NULL, 0, NULL, NULL, NULL, NULL, 0)) {
		WCHAR mounted_fs[32] = {};
		InterlockedExchange(&resize_ntfs_volume,
			volume_guid_path[0] &&
			GetVolumeInformationW(path, NULL, 0, NULL, NULL, NULL,
				mounted_fs, _countof(mounted_fs)) && _wcsicmp(mounted_fs, L"NTFS") == 0);
		SetVolumeLabel(vol, label);
		InterlockedExchange(&telemetry_state, AIMTK_TELEMETRY_STATE_RUNNING);
		if (resize_ready_event && dynamic_ramdisk) SetEvent(resize_ready_event);
	} else
		InterlockedExchange(&telemetry_state, AIMTK_TELEMETRY_STATE_FAILED);
	return 0;
}

static void disp_message(WCHAR *disp_text, WCHAR *arg, BOOL style)
{
	_snwprintf(txt, _countof(txt) - 1, disp_text, arg);
	WTSSendMessage(WTS_CURRENT_SERVER_HANDLE, WTSGetActiveConsoleSessionId(), L"AIM Toolkit", 24, txt, (wcslen(txt) + 1) * sizeof(WCHAR), style & ~(MSG_WAIT), 0, &msg_resp, (style & MSG_WAIT) != 0);
}

static void disp_err_mem(unsigned char type)
{
	ULONGLONG t = GetTickCount64();

	switch (type) {
	case LOW_MEM:
		InterlockedIncrement64(&low_memory_warnings);
		if (t - err_lowmem_time >= 30000) {
			disp_message(L"Warning: low system memory.\n(drive %s)\n\n'Cancel' disables this message for 30 sec.", drive_arg, MB_OKCANCEL | MB_ICONWARNING | MSG_WAIT);
			err_lowmem_time = msg_resp == IDOK ? 0 : GetTickCount64();
		}
		break;
	case ALLOC_ERR:
		if (t - err_alloc_time >= 30000) {
			_snwprintf(txt, _countof(txt) - 1, L"Error 0x%08X: cannot allocate memory.\n(drive %s)\n\n'Cancel' disables this message for 30 sec but some data will be lost.", err, drive_arg);
			WTSSendMessage(WTS_CURRENT_SERVER_HANDLE, WTSGetActiveConsoleSessionId(), L"AIM Toolkit", 24, txt, (wcslen(txt) + 1) * sizeof(WCHAR), MB_RETRYCANCEL | MB_ICONERROR, 0, &msg_resp, TRUE);
			err_alloc_time = msg_resp == IDRETRY ? 0 : GetTickCount64();
		}
		break;
	case AWE_ERR1:
		if (t - err_alloc_time >= 30000) {
			_snwprintf(txt, _countof(txt) - 1, L"Error %u: cannot allocate AWE memory.\n(drive %s)\n\n'Cancel' disables this message for 30 sec but some data will be lost.", GetLastError(), drive_arg);
			WTSSendMessage(WTS_CURRENT_SERVER_HANDLE, WTSGetActiveConsoleSessionId(), L"AIM Toolkit", 24, txt, (wcslen(txt) + 1) * sizeof(WCHAR), MB_RETRYCANCEL | MB_ICONERROR, 0, &msg_resp, TRUE);
			err_alloc_time = msg_resp == IDRETRY ? 0 : GetTickCount64();
		}
		break;
	case AWE_ERR2:
		if (t - err_alloc_time >= 30000) {
			disp_message(L"Error: cannot allocate requested AWE memory.\n(drive %s)\n\nClick 'Cancel' to disable this message for 30 sec but some data will be lost.", drive_arg, MB_RETRYCANCEL | MB_ICONERROR | MSG_WAIT);
			err_alloc_time = msg_resp == IDRETRY ? 0 : GetTickCount64();
		}
	}
}

static void make_event_name()
{
	WCHAR *ptr = &txt[13];

	_snwprintf(txt, MAX_PATH - 1, L"Global\\RamDyn_%s", drive_arg);
	do if (*ptr == '\\') *ptr = '/'; while (*(++ptr));
}

static LRESULT __stdcall WndProc(HWND hWnd, UINT Msg, WPARAM wParam, LPARAM lParam)
{
	HANDLE h_aimapi;

	if (Msg == WM_ENDSESSION) {
		if (n_device != IMSCSI_AUTO_DEVICE_NUMBER) {
			h_aimapi = LoadLibraryA("aimapi.dll");
			ImScsiOpenScsiAdapter = (void*)GetProcAddress(h_aimapi, "ImScsiOpenScsiAdapter");
			ImScsiRemoveDeviceByNumber = (void*)GetProcAddress(h_aimapi, "ImScsiRemoveDeviceByNumber");
			ImScsiRemoveDeviceByNumber(NULL, ImScsiOpenScsiAdapter(NULL), (DEVICE_NUMBER)n_device);
		}
		return 0;
	} else
		return DefWindowProc(hWnd, Msg, wParam, lParam);
}

__declspec(noreturn) static DWORD __stdcall msg_window(LPVOID lpParam)
{
	MSG msg;
	WNDCLASSA wc = {};

	wc.lpfnWndProc = WndProc;
	wc.lpszClassName = "X";
	RegisterClassA(&wc);
	CreateWindowA("X", NULL, WS_POPUP, 0, 0, 0, 0, NULL, NULL, NULL, NULL);

	for (;;) {
		GetMessage(&msg, NULL, 0, 0);
		DispatchMessage(&msg);
	}
}


int __stdcall wWinMain(HINSTANCE hinstance, HINSTANCE hPrevInstance, LPWSTR lpCmdLine, int nCmdShow)
{
	int argc, numa_arg_index, numa_arg_min_argc;
	WCHAR **argv, **env, *str_ptr;
	_startupinfo si = {};
	HANDLE token;
	TOKEN_PRIVILEGES tok_priv;
	int CPUInfo[4], i;
	SIZE_T alloc_size;
	DWORD session_id, large_page_minimum;
	unsigned char sid[SECURITY_MAX_SID_SIZE];
	DWORD sid_size = sizeof sid;
	PACL pACL = NULL;
	EXPLICIT_ACCESS ea = {GENERIC_ALL, SET_ACCESS, SUB_CONTAINERS_AND_OBJECTS_INHERIT, {NULL, NO_MULTIPLE_TRUSTEE, TRUSTEE_IS_SID, TRUSTEE_IS_WELL_KNOWN_GROUP, (LPTSTR)sid}};
	SECURITY_DESCRIPTOR sd;
	SECURITY_ATTRIBUTES sa = {sizeof(SECURITY_ATTRIBUTES), &sd, FALSE};
	unsigned int eax, edx;

	/*__int64 t;
	void *p = NULL;
	alloc_size = DEF_BUFFER_SIZE;
	NtAllocateVirtualMemory(NtCurrentProcess(), &p, 0, &alloc_size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
	t = _rdtsc();
	for (i = 0; i < 100000; i++) data_search_sse2(p, DEF_BUFFER_SIZE);
	printf("%lld\n", _rdtsc() - t);
	t = _rdtsc();
	for (i = 0; i < 100000; i++) data_search_avx(p, DEF_BUFFER_SIZE);
	printf("%lld\n", _rdtsc() - t);
	ExitProcess(0);*/

	__wgetmainargs(&argc, &argv, &env, 0, &si);
	if (argc < 3) {
syntax_help:
		MessageBoxA(NULL, "RamDyn.exe MountPoint Size|ImageFile CleanRatio|TRIM [CleanTimer CleanMaxActivity] MemoryType BlockSize FormatParam Label SectorSize Removable [NumaNode]\n\n"
						  "* MountPoint: a drive letter followed by a colon, or the full path to an empty NTFS folder.\n"
						  "* Size|ImageFile: size of the volume, in KB. With at least one non-numeric character, it is assumed to be the name of an image file to load. "
											"0 triggers the cleanup function for the specified mount point, if TRIM is not used (following parameters are ignored).\n"
						  "* CleanRatio: with -1, TRIM commands are used in replacement of the cleanup function, and the 2 following parameters are not used; "
										"otherwise, it's an approximate ratio, per 1000, of the total drive space from which the cleanup function attempts to free the memory of the deleted files (default: 10).\n"
						  "* CleanTimer: minimal time between 2 cleanups (default: 10).\n"
						  "* CleanMaxActivity: the cleanup function waits until reads and writes are below this value, in MB/s (default: 10).\n"
						  "* MemoryType: use 0 for allocating virtual memory, 1 for AWE physical memory, 2 for large-page physical memory (default: 0); "
											"allocating physical memory requires the privilege to lock pages in memory in the local group policy.\n"
						  "* BlockSize: size of memory blocks, in power of 2, from 12 (4 KB) to 30 (1 GB) (default: 20).\n"
						  "* FormatParam: parameters to pass to format.com. /q /y are already added.\n"
						  "* Label: Volume label.\n"
						  "* SectorSize: Sector size, in bytes (default: 512).\n"
						  "* Removable: use 1 to get a removable media, 0 for a fixed media (default: 0).\n"
						  "* NUMA: -1 for Windows default, -2 for automatic local-node preference, or a NUMA node number (default: -1).",
					"Syntax", MB_OK);
		ExitProcess(1);
	}
	drive_arg = argv[1];
	dynamic_ramdisk = FALSE;

	str_ptr = image_file_name = argv[2];
	if (argc < 10 || !*str_ptr) goto syntax_help;
	while (*str_ptr >= '0' && *str_ptr <= '9') str_ptr++;
	if (!*str_ptr) {
		if ((vol_size = _wtoi64(argv[2]) << 10))
			proxy_info.file_size = vol_size + MBR_SPACE;
		else {
			make_event_name();
			NtSetEvent(OpenEvent(EVENT_MODIFY_STATE, FALSE, txt), NULL);
			ExitProcess(0);
		}
	} else {
		if ((h_image = CreateFile(argv[2], GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL)) == INVALID_HANDLE_VALUE) ExitProcess(1);
		GetFileSizeEx(h_image, (LARGE_INTEGER*)&proxy_info.file_size);
	}
	dynamic_ramdisk = (h_image == INVALID_HANDLE_VALUE);

	if ((clean_ratio = _wtoi(argv[3])) == -1) {
		proxy_info.flags = IMDPROXY_FLAG_SUPPORTS_UNMAP;
		argv -= 2;
		numa_arg_index = 12;
		numa_arg_min_argc = 11;
	} else {
		if (argc < 12) goto syntax_help;
		clean_timer.QuadPart = _wtoi64(argv[4]) * -10000000;
		max_activity = _wtoi64(argv[5]) << 20;
		numa_arg_index = 12;
		numa_arg_min_argc = 13;
	}
	if (argc >= numa_arg_min_argc) {
		WCHAR *end_ptr;
		unsigned long parsed_node;
		if (!wcscmp(argv[numa_arg_index], L"-2"))
			numa_preferred_node = AIMTK_NUMA_NODE_AUTO;
		else if (!wcscmp(argv[numa_arg_index], L"-1"))
			numa_preferred_node = AIMTK_NUMA_NODE_DEFAULT;
		else {
			parsed_node = wcstoul(argv[numa_arg_index], &end_ptr, 10);
			if (!*argv[numa_arg_index] || *end_ptr || parsed_node > 0xFFFFUL) {
				MessageBoxW(NULL, L"The NUMA preference must be -1, -2, or a node number from 0 to 65535.", L"RamDyn", MB_OK | MB_ICONERROR);
				ExitProcess(1);
			}
			/* A saved node may no longer exist after hardware/firmware changes.
			   Let the allocation helpers fall back rather than blocking startup. */
			numa_preferred_node = (DWORD)parsed_node;
		}
	}
	if (argv[6][1] != 0 || argv[6][0] < '0' || argv[6][0] > '2') goto syntax_help;
	physical = argv[6][0] - '0';

	mem_block_size_shift = _wtoi(argv[7]);
	if (mem_block_size_shift < 12) mem_block_size_shift = 12;
	if (mem_block_size_shift > 30) mem_block_size_shift = 30;
	if (physical == 2) {
		large_page_minimum = GetLargePageMinimum();
		if (!large_page_minimum || (large_page_minimum & (large_page_minimum - 1))) {
			SetLastError(ERROR_NOT_SUPPORTED);
			MessageBoxW(NULL, L"Large-page allocation is not supported on this system.", L"RamDyn", MB_OK | MB_ICONERROR);
			ExitProcess(1);
		}
		i = _bit_scan_forward(large_page_minimum);
		if (mem_block_size_shift < i) mem_block_size_shift = i;
	}
	mem_block_size = 1 << mem_block_size_shift;
	mem_block_size_mask = mem_block_size - 1;

	format_param = argv[8];
	label = argv[9];
	sector_size = _wtoi(argv[10]);
	rem = argv[11][0] - '0';

	telemetry_allocation_method = (DWORD)physical;
	telemetry_reclamation_method = clean_ratio == -1 ? 1 : (clean_timer.QuadPart ? 2 : 0);
	InterlockedExchange64(&telemetry_disk_size, (LONG64)proxy_info.file_size);
	telemetry_memory_block_size = (DWORD)mem_block_size;
	telemetry_init(); /* Monitoring is optional; a mapping failure must not prevent mounting. */
	lifetime_stats_init(); /* Lifetime statistics are optional and never gate mounting. */
	InitializeCriticalSection(&metadata_lock);
	metadata_lock_ready = TRUE;
	InitializeCriticalSection(&cleanup_lock);
	cleanup_lock_ready = TRUE;

	if (proxy_info.file_size > (ULONGLONG)((SIZE_T)-1) - (ULONGLONG)mem_block_size_mask) {
		SetLastError(ERROR_ARITHMETIC_OVERFLOW);
		MessageBoxW(NULL, L"RAM disk metadata size exceeds the supported address space.", L"RamDyn", MB_OK | MB_ICONERROR);
		ExitProcess(1);
	}
	n_total_blocks = (SIZE_T)((proxy_info.file_size + mem_block_size_mask) / mem_block_size);
	if (!n_total_blocks) {
		SetLastError(ERROR_INVALID_PARAMETER);
		MessageBoxW(NULL, L"RAM disk size must be greater than zero.", L"RamDyn", MB_OK | MB_ICONERROR);
		ExitProcess(1);
	}

	if (physical) {
		tok_priv.PrivilegeCount = 1;
		tok_priv.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
		current_process = GetCurrentProcess();
		if (!OpenProcessToken(current_process, TOKEN_ADJUST_PRIVILEGES, &token) ||
			!LookupPrivilegeValueA(NULL, "SeLockMemoryPrivilege", &tok_priv.Privileges[0].Luid) ||
			!AdjustTokenPrivileges(token, FALSE, &tok_priv, 0, NULL, NULL) ||
			GetLastError() != ERROR_SUCCESS)
			ExitProcess(1);
		NtClose(token);
		GetSystemInfo(&sys);
	}
	if (physical == 1) {
		if (!(n_pages = mem_block_size / sys.dwPageSize) ||
			n_total_blocks > ((SIZE_T)-1) / n_pages / sizeof(*pfn) ||
			n_total_blocks > ((SIZE_T)-1) / sizeof(*allocated_block)) {
			SetLastError(ERROR_ARITHMETIC_OVERFLOW);
			fail_metadata_allocation(L"AWE page tables");
		}
		alloc_size = n_pages * n_total_blocks * sizeof(*pfn);
		if (!allocate_nt_region(alloc_size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE, (PVOID*)&pfn))
			fail_metadata_allocation(L"AWE PFN table");
		alloc_size = n_total_blocks * sizeof(*allocated_block);
		if (!allocate_nt_region(alloc_size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE, (PVOID*)&allocated_block))
			fail_metadata_allocation(L"AWE allocation bitmap");
		alloc_size = mem_block_size;
		if (!allocate_nt_region(alloc_size, MEM_RESERVE | MEM_PHYSICAL, PAGE_READWRITE, &virtual_mem_ptr))
			fail_metadata_allocation(L"AWE virtual mapping");
	} else {
		if (physical == 2) alloc_flags = MEM_LARGE_PAGES | MEM_COMMIT | MEM_RESERVE;
		if (n_total_blocks > ((SIZE_T)-1) / sizeof(*ptr_table)) {
			SetLastError(ERROR_ARITHMETIC_OVERFLOW);
			fail_metadata_allocation(L"virtual backing table");
		}
		alloc_size = n_total_blocks * sizeof(*ptr_table);
		if (!allocate_nt_region(alloc_size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE, (PVOID*)&ptr_table))
			fail_metadata_allocation(L"virtual backing table");
	}

	__cpuid(CPUInfo, 1);
	data_search = data_search_sse2;
	if ((CPUInfo[2] & 0x18000000) == 0x18000000) {
		asm("xgetbv" : "=a" (eax), "=d" (edx) : "c" (0));
		if ((eax & 6) == 6) data_search = data_search_avx;
	}

	SetProcessShutdownParameters(0x100, 0);
	ProcessIdToSessionId(GetCurrentProcessId(), &session_id);
	if (session_id) CreateThread(NULL, 0, msg_window, NULL, 0, NULL);

	if (clean_timer.QuadPart) {
		CreateWellKnownSid(WinWorldSid, NULL, (SID*)sid, &sid_size);
		SetEntriesInAcl(1, &ea, NULL, &pACL);
		InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION);
		SetSecurityDescriptorDacl(&sd, TRUE, pACL, FALSE);
		make_event_name();
		h_event = CreateEvent(&sa, FALSE, FALSE, txt);
		CreateThread(NULL, 0, mem_clean, NULL, 0, NULL);
	}

	ExitProcess(do_comm());
}
