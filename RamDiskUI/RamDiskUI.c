#define OEMRESOURCE
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#include <windows.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wtsapi32.h>
#include <stdio.h>
#include <winternl.h>
#include <ntstatus.h>
#include <ntdef.h>
#include <aclapi.h>
#include <ntsecapi.h>
#include "resource.h"
#pragma GCC diagnostic ignored "-Wunknown-pragmas"
#include "..\inc\common.h"
#include "..\inc\aimtk.h"
#include "..\inc\telemetry.h"
#include "..\inc\numa.h"
#include "..\inc\folders.h"

static HANDLE (WINAPI *ImScsiOpenDeviceByMountPoint)(LPCWSTR, DWORD);
static BOOL (WINAPI *ImScsiGetDeviceNumbersForVolumeEx)(HANDLE, PDEVICE_NUMBER, LPBYTE, DWORD, LPDWORD);
static BOOL (WINAPI *ImScsiCreateDevice)(HWND, HANDLE, PDEVICE_NUMBER, PLARGE_INTEGER, LPDWORD, PLARGE_INTEGER, LPDWORD, LPCWSTR, BOOL, LPWSTR, BOOL);
static HANDLE (WINAPI *ImScsiOpenDiskByDeviceNumber)(DEVICE_NUMBER, DWORD, LPDWORD);
static BOOL (WINAPI *ImScsiRescanScsiAdapter)();

NTSYSAPI NTSTATUS NTAPI RtlGetVersion(IN OUT PRTL_OSVERSIONINFOW lpVersionInformation);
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

typedef union {struct {unsigned char filesystem, compress, pad[2];}; unsigned long l;} FS_DATA;

static SERVICE_STATUS_HANDLE SvcStatusHandle;
static SERVICE_STATUS SvcStatus = {SERVICE_WIN32_OWN_PROCESS, SERVICE_RUNNING, SERVICE_ACCEPT_STOP, NO_ERROR, 0, 0, 3600000};
static SC_HANDLE h_scman, h_svc, h_ShellHWDetection;
static SERVICE_STATUS ss_ShellHWDetection;
static SERVICE_NOTIFY sn_ShellHWDetection = {SERVICE_NOTIFY_STATUS_CHANGE};
static BOOL ShellHWDetection_ok_to_run = FALSE;

static HINSTANCE hinst;
static HICON hIcon, hIcon_warn;
static _Bool init1_ok = FALSE, init2_ok = FALSE, init3_ok = FALSE, apply_ok = TRUE;
static HKEY registry_key;
static SECURITY_ATTRIBUTES sa;

static UINT min_size[4][9] = {{2761, 2752, 2754, 2757, 2761, 2785, 2849, 2977, 3009},
							  {65, 65, 65, 65, 65, 65, 65, 65, 65}, // 20 KB for FAT, but minimal volume size for driver 2.0.8 is 65537
							  {36860, 36860, 69623, 135150, 266204, 528312, 1052528, 2100960, 4197824},
							  {181, 181, 181, 181, 181, 208, 288, 448, 768}};
static UINT max_size[2][9] = {{4194003, 33039, 65802, 131329, 262383, 524491, 1048707, 2097139, 4194003},
							  {33555455, 2125824, 4214784, 8392705, 16744451, 33456135, 33555455, 33555455, 33555455}};
static char unit_list[] = {'K', 'M', 'G'};
static WCHAR *filesystem_list[] = {L"NTFS", L"FAT", L"FAT32", L"exFAT"};
static char *compress_list[] = {"", "/c "};
static char *cluster_list[] = {"", "/a:512", "/a:1024", "/a:2048", "/a:4096", "/a:8192", "/a:16k", "/a:32k", "/a:64k"};
static char *quickf_list[] = {"", "/q "};
static WCHAR *param_list[] = {L"DriveSize", L"Unit", L"Dynamic", L"FileSystem", L"TempFolder", L"AutoFolders", L"Cluster", L"Label", L"QuickFormat", L"Awealloc", L"Removable", L"SectorSize",
							  L"DynMethod", L"CleanRatio", L"CleanTimer", L"MaxActivity", L"BlockSize", L"NumaNode", L"RDMountPoint", L"RunObject", L"ImageFile"};
static WCHAR *param_list_sync[] = {L"ImageFile", L"SyncFlags", L"SyncExcluded", L"RDMountPoint", L"VolumeID", L"SyncInterval"};
static WCHAR *param_list_sync_status[] = {L"SyncStatus", L"SyncInterrupted", L"SyncLastAttempt", L"SyncLastDurationMs", L"SyncFilesCopied", L"SyncBytesCopied", L"SyncFilesDeleted", L"SyncErrorCount", L"SyncLastError", L"SyncLastSuccess"};
static FS_DATA fsys = {};
static DWORD drive_size = 64, unit = 1, dynamic = FALSE, wanted_drive = 'R', win_boot = TRUE, temp_folder = TRUE;
static WCHAR auto_folders[AIMTK_AUTO_FOLDER_LIST_MAX_CHARS] = AIMTK_DEFAULT_AUTO_FOLDER_LIST;
static DWORD cluster = 0, quick_format = TRUE, awealloc = FALSE, rem = FALSE, sector_size = 512, use_mount_point = 0, mount_current = FALSE, sync_flags = 0x6, volume_id;
static DWORD sync_interval = 0;
static DWORD dyn_method = 0, clean_ratio = 10, clean_timer = 10, max_activity = 10, block_size = 20, numa_node = AIMTK_NUMA_NODE_DEFAULT;
static WCHAR label[33], mount_point[MAX_PATH] = {}, image_file[MAX_PATH + 1] = {}, run_object[MAX_PATH] = {}, sync_excluded[500];
static DWORD reg_use_MP, reg_image_file, reg_sync_flags;
static BOOL mount_file, mount_dir;
static WCHAR drive_list[26][4] = {}, drive_select[3];
static UINT drive_default;
static DWORD mask0, show_explorer = 1, large_page_support_ok = TRUE;

static WCHAR svc_cmd_line[MAX_PATH + 16], hlp_svc_path[MAX_PATH + 4], key_name[16];
static HWND hwnd[5];
static BOOL item_enable;
static HWND hwnd_edit1, hwnd_edit2, hwnd_edit3, hwnd_edit5, hwnd_edit6, hwnd_check1, hwnd_check2, hwnd_check3, hwnd_check4, hwnd_check5, hwnd_check7, hwnd_check8, hwnd_check11;
static HWND hwnd_combo2, hwnd_combo3, hwnd_combo5, hwnd_sync_interval, hwnd_combo_numa, hwnd_pbutton2, hwnd_pbutton3, hwnd_pbutton7, hwnd_edit11, hwnd_edit12, hwnd_edit13, hwnd_edit14, hwnd_rb1, hwnd_rb2, hwnd_rb3;
static COMBOBOXINFO combo4;
static HANDLE monitor_mapping;
static const AIMTK_RAMDISK_TELEMETRY *monitor_view;
static WCHAR monitor_path[MAX_PATH];
static ULONGLONG monitor_previous_read, monitor_previous_write, monitor_previous_tick;
static ULONGLONG monitor_gauge_allocated_bytes, monitor_gauge_capacity_bytes;
static const DWORD sync_interval_values[] = {0, 5, 15, 30, 60};

static RECT circle = {13, 208, 18, 213}, icon_coord = {};
static COLORREF color;
static HWND hTTip;
static WCHAR TTip_txt[200] = {};
static _Bool ttip_on_disabled_ctrl;

enum {
	TITLE, PS_OK, PS_EXIT,
	TAB1_0, TAB1_1, TAB1_2, TAB1_3, TAB1_4, TAB1_5, TAB1_6, TAB1_7, TAB1_8, TAB1_9, TAB1_10, TAB1_11,
	TTIP1_1, TTIP1_2, TTIP1_3, TTIP1_4, TTIP1_5, TTIP1_6, TTIP1_7,
	TAB2_0, TAB2_1, TAB2_2, TAB2_3, TAB2_4, TAB2_5, TAB2_6, TAB2_7, TAB2_8, TAB2_9, TAB2_10, TAB2_11, TAB2_12, TAB2_13, TAB2_14,
	CLUST_0, CLUST_1, CLUST_2, CLUST_3, CLUST_4, CLUST_5, CLUST_6, CLUST_7, CLUST_8,
	TTIP2_1, TTIP2_2, TTIP2_3, TTIP2_4, TTIP2_5, TTIP2_6, TTIP2_7, TTIP2_8, TTIP2_9, TTIP2_10,
	TAB3_0, TAB3_1, TAB3_2, TAB3_3, TAB3_4, TAB3_5, TAB3_6,
	TTIP3_1, TTIP3_2, TTIP3_3, TTIP3_4,
	DYNAWE_1, DYNAWE_2, DYNAWE_3,
	MSG_0, MSG_1, MSG_2, MSG_3, MSG_4, MSG_5, MSG_6, MSG_7, MSG_8, MSG_9, MSG_10, MSG_11, MSG_12, MSG_13, MSG_14, MSG_15, MSG_16, MSG_17, MSG_18, MSG_19, MSG_20, MSG_21, MSG_22, MSG_23, MSG_24, MSG_25, MSG_26, MSG_27,
	TEMP_1, TEMP_2, TEMP_3, TEMP_4, TEMP_5, TEMP_6, TEMP_7, TEMP_8, TEMP_9, TEMP_10, TEMP_11,
	DYN_1, DYN_2, DYN_3, DYN_4, DYN_5, DYN_6, DYN_7, DYN_8, DYN_9, DYN_10, DYN_11, DYN_12, DYN_13, DYN_14,
	DYNTT_1, DYNTT_2, DYNTT_3, DYNTT_4, DYNTT_5,
	WARN_1, WARN_2, WARN_3, WARN_4,
	NB_TXT
};
static WCHAR *t[NB_TXT] = {};

static BOOL load_lang(void)
{
	HANDLE h;
	LARGE_INTEGER size;
	WCHAR *buf, *current_str, *context;
	DWORD dw;
	int i;

	ZeroMemory(t, sizeof(t));
	h = CreateFile(L"lang.txt", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
		NULL, OPEN_EXISTING, 0, NULL);
	if (h == INVALID_HANDLE_VALUE)
		return FALSE;

	if (!GetFileSizeEx(h, &size) || size.QuadPart < sizeof(WCHAR) ||
		size.QuadPart > (1 << 17) || size.QuadPart % sizeof(WCHAR)) {
		CloseHandle(h);
		return FALSE;
	}

	buf = VirtualAlloc(NULL, (SIZE_T)size.QuadPart + sizeof(WCHAR),
		MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
	if (!buf) {
		CloseHandle(h);
		return FALSE;
	}

	if (!ReadFile(h, buf, (DWORD)size.QuadPart, &dw, NULL) ||
		dw != (DWORD)size.QuadPart) {
		CloseHandle(h);
		VirtualFree(buf, 0, MEM_RELEASE);
		return FALSE;
	}
	CloseHandle(h);
	buf[dw / sizeof(WCHAR)] = 0;

	current_str = wcsstr(buf, L"[RamDiskUI]");
	if (!current_str) {
		VirtualFree(buf, 0, MEM_RELEASE);
		return FALSE;
	}

	context = NULL;
	if (!wcstok(current_str, L"\r\n", &context)) {
		VirtualFree(buf, 0, MEM_RELEASE);
		return FALSE;
	}
	for (i = 0; i < NB_TXT; i++) {
		t[i] = wcstok(NULL, L"\r\n", &context);
		if (!t[i]) {
			ZeroMemory(t, sizeof(t));
			VirtualFree(buf, 0, MEM_RELEASE);
			return FALSE;
		}
	}

	for (i = 0; i < (int)(dw / sizeof(WCHAR)); i++)
		if (buf[i] == '#') buf[i] = '\n';

	/* t[] points into buf, which remains valid for the process lifetime. */
	return TRUE;
}


static DWORD start_process(WCHAR *cmd, BYTE wait)
{
	STARTUPINFO si = {sizeof si};
	PROCESS_INFORMATION pi;
	DWORD dw = 1;

	if (CreateProcess(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
		if (wait) {
			WaitForSingleObject(pi.hProcess, INFINITE);
			GetExitCodeProcess(pi.hProcess, &dw);
		}
		CloseHandle(pi.hProcess);
		CloseHandle(pi.hThread);
	}
	return dw;
}

static BOOL create_directory_component(LPCWSTR path)
{
	DWORD attributes, error;

	if (CreateDirectoryW(path, &sa)) return TRUE;
	error = GetLastError();
	if (error == ERROR_ALREADY_EXISTS) {
		attributes = GetFileAttributesW(path);
		if (attributes != INVALID_FILE_ATTRIBUTES &&
			(attributes & FILE_ATTRIBUTE_DIRECTORY) &&
			!(attributes & FILE_ATTRIBUTE_REPARSE_POINT))
			return TRUE;
		SetLastError(ERROR_CANT_ACCESS_FILE);
		return FALSE;
	}
	SetLastError(error);
	return FALSE;
}

/* volume_root is the mounted volume path, including its trailing backslash.
   Do not walk or reject the mount-point component itself; inspect only paths
   created inside the RAM disk. */
static BOOL create_ramdisk_subdirectory(LPCWSTR volume_root, LPCWSTR relative_path)
{
	WCHAR path[MAX_PATH + 64];
	SIZE_T root_length, relative_length;
	WCHAR *cursor;

	if (!volume_root || !relative_path || !*relative_path) {
		SetLastError(ERROR_INVALID_PARAMETER);
		return FALSE;
	}
	root_length = wcslen(volume_root);
	relative_length = wcslen(relative_path);
	if (!root_length || volume_root[root_length - 1] != L'\\' ||
		root_length + relative_length + 1 > _countof(path)) {
		SetLastError(ERROR_FILENAME_EXCED_RANGE);
		return FALSE;
	}
	CopyMemory(path, volume_root, root_length * sizeof(WCHAR));
	CopyMemory(path + root_length, relative_path, (relative_length + 1) * sizeof(WCHAR));

	cursor = path + root_length;
	for (; *cursor; cursor++) {
		if (*cursor == L'\\') {
			WCHAR saved = *cursor;
			DWORD error;
			*cursor = 0;
			if (!create_directory_component(path)) {
				error = GetLastError();
				*cursor = saved;
				SetLastError(error);
				return FALSE;
			}
			*cursor = saved;
		}
	}
	return create_directory_component(path);
}

static BOOL read_auto_folder_setting(HKEY key, LPCWSTR value_name,
    LPWSTR buffer, SIZE_T cch_buffer)
{
    DWORD type = 0, bytes;
    SIZE_T chars;
    LONG result;

    if (!key || !value_name || !buffer || !cch_buffer ||
        cch_buffer > MAXDWORD / sizeof(WCHAR)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    bytes = (DWORD)(cch_buffer * sizeof(WCHAR));
    result = RegQueryValueExW(key, value_name, NULL, &type, (BYTE*)buffer, &bytes);
    if (result != ERROR_SUCCESS) {
        SetLastError((DWORD)result);
        return FALSE;
    }

    if (type != REG_SZ || bytes < sizeof(WCHAR) ||
        bytes > cch_buffer * sizeof(WCHAR) || bytes % sizeof(WCHAR)) {
        SetLastError(ERROR_INVALID_DATA);
        return FALSE;
    }

    chars = bytes / sizeof(WCHAR);
    /* REG_SZ must include exactly one terminal NUL. Reject truncated values
       and embedded NULs rather than silently using a stale/partial list. */
    if (buffer[chars - 1] != 0 || wcslen(buffer) != chars - 1 ||
        !AIMTKValidateAutoFolderList(buffer, (DWORD)cch_buffer, NULL)) {
        SetLastError(ERROR_INVALID_DATA);
        return FALSE;
    }

    return TRUE;
}

static BOOL create_ramdisk_standard_folders(LPCWSTR volume_root, LPCWSTR folder_list)
{
    const WCHAR *cursor = folder_list;
    DWORD bad_line = 0;
    if (!AIMTKValidateAutoFolderList(folder_list, AIMTK_AUTO_FOLDER_LIST_MAX_CHARS, &bad_line)) {
        SetLastError(ERROR_INVALID_NAME);
        return FALSE;
    }
    while (*cursor) {
        const WCHAR *line_start = cursor;
        SIZE_T line_length, j;
        WCHAR relative_path[MAX_PATH];
        while (*cursor && *cursor != L'\r' && *cursor != L'\n') ++cursor;
        line_length = (SIZE_T)(cursor - line_start);
        while (line_length && (*line_start == L' ' || *line_start == L'\t')) { ++line_start; --line_length; }
        while (line_length && (line_start[line_length-1] == L' ' || line_start[line_length-1] == L'\t')) --line_length;
        if (line_length) {
            CopyMemory(relative_path, line_start, line_length * sizeof(WCHAR));
            relative_path[line_length] = 0;
            for (j = 0; j < line_length; ++j)
                if (relative_path[j] == L'/') relative_path[j] = L'\\';
            if (!create_ramdisk_subdirectory(volume_root, relative_path)) return FALSE;
        }
        if (*cursor == L'\r') { ++cursor; if (*cursor == L'\n') ++cursor; }
        else if (*cursor == L'\n') ++cursor;
    }
    return TRUE;
}

static unsigned int crc32(void *message, int size) {
	unsigned int i, j, crc = 0xffffffff;

	for (i = 0; i < size; i++) {
		crc ^= ((char*)message)[i];
		for (j = 8; j > 0; j--)
			crc = (crc >> 1) ^ (0xedb88320 & -(crc & 1));
	}
	return ~crc;
}

static void populate_numa_combo(HWND hDlg)
{
    ULONGLONG available_bytes;
    ULONG highest_node = 0, node;
    DWORD selected = CB_ERR, stored_node;
    WCHAR label[80];
    LRESULT index;

    hwnd_combo_numa = GetDlgItem(hDlg, ID_COMBO7);
    SendMessage(hwnd_combo_numa, CB_RESETCONTENT, 0, 0);

    index = SendMessage(hwnd_combo_numa, CB_ADDSTRING, 0, (LPARAM)L"Windows default");
    SendMessage(hwnd_combo_numa, CB_SETITEMDATA, index, (LPARAM)AIMTK_NUMA_NODE_DEFAULT);
    if (numa_node == AIMTK_NUMA_NODE_DEFAULT) selected = (DWORD)index;

    index = SendMessage(hwnd_combo_numa, CB_ADDSTRING, 0, (LPARAM)L"Automatic local-node preference");
    SendMessage(hwnd_combo_numa, CB_SETITEMDATA, index, (LPARAM)AIMTK_NUMA_NODE_AUTO);
    if (numa_node == AIMTK_NUMA_NODE_AUTO) selected = (DWORD)index;

    /* HighestNodeNumber is an upper bound, not a node count. Probe every
       candidate because NUMA node identifiers are not guaranteed contiguous. */
    if (GetNumaHighestNodeNumber(&highest_node)) {
        if (highest_node > 0xFFFFUL) highest_node = 0xFFFFUL;
        for (node = 0; node <= highest_node; node++) {
            if (GetNumaAvailableMemoryNodeEx((USHORT)node, &available_bytes)) {
                _snwprintf(label, _countof(label) - 1, L"NUMA node %lu (preferred)", node);
                label[_countof(label) - 1] = 0;
                index = SendMessage(hwnd_combo_numa, CB_ADDSTRING, 0, (LPARAM)label);
                SendMessage(hwnd_combo_numa, CB_SETITEMDATA, index, (LPARAM)node);
                if (numa_node == node) selected = (DWORD)index;
            }
            if (node == 0xFFFFUL) break;
        }
    }

    /* Preserve an explicitly saved node even if this machine no longer has it.
       RamDyn validates it before allocating, and the UI makes that state visible. */
    if (selected == CB_ERR && numa_node != AIMTK_NUMA_NODE_DEFAULT && numa_node != AIMTK_NUMA_NODE_AUTO) {
        _snwprintf(label, _countof(label) - 1, L"NUMA node %lu (unavailable)", numa_node);
        label[_countof(label) - 1] = 0;
        index = SendMessage(hwnd_combo_numa, CB_ADDSTRING, 0, (LPARAM)label);
        SendMessage(hwnd_combo_numa, CB_SETITEMDATA, index, (LPARAM)numa_node);
        selected = (DWORD)index;
    }
    if (selected == CB_ERR) selected = 0;
    SendMessage(hwnd_combo_numa, CB_SETCURSEL, selected, 0);
    stored_node = (DWORD)SendMessage(hwnd_combo_numa, CB_GETITEMDATA, selected, 0);
    if (stored_node != CB_ERR) numa_node = stored_node;
}

static void monitor_close_mapping(void)
{
    if (monitor_view) UnmapViewOfFile((LPCVOID)monitor_view);
    if (monitor_mapping) CloseHandle(monitor_mapping);
    monitor_view = NULL;
    monitor_mapping = NULL;
    monitor_previous_read = monitor_previous_write = monitor_previous_tick = 0;
    monitor_gauge_allocated_bytes = monitor_gauge_capacity_bytes = 0;
}

static void monitor_get_mount_path(LPWSTR path, SIZE_T cchPath)
{
    if (use_mount_point && mount_point[0])
        _snwprintf(path, cchPath - 1, L"%s", mount_point);
    else if (drive_select[0])
        _snwprintf(path, cchPath - 1, L"%s", drive_select);
    else
        _snwprintf(path, cchPath - 1, L"%c:", wanted_drive);
    path[cchPath - 1] = 0;
}

static BOOL monitor_open_mapping(void)
{
    WCHAR mapping_name[64];

    monitor_close_mapping();
    monitor_get_mount_path(monitor_path, _countof(monitor_path));
    AimtkTelemetryMappingName(monitor_path, mapping_name, _countof(mapping_name));
    monitor_mapping = OpenFileMappingW(FILE_MAP_READ, FALSE, mapping_name);
    if (!monitor_mapping) return FALSE;
    monitor_view = (const AIMTK_RAMDISK_TELEMETRY*)MapViewOfFile(
        monitor_mapping, FILE_MAP_READ, 0, 0, sizeof(AIMTK_RAMDISK_TELEMETRY));
    if (!monitor_view) {
        CloseHandle(monitor_mapping);
        monitor_mapping = NULL;
        return FALSE;
    }
    return TRUE;
}

static BOOL monitor_read_snapshot(AIMTK_RAMDISK_TELEMETRY *snapshot)
{
    LONG before, after;
    int attempts;

    if (!monitor_view || !snapshot) return FALSE;
    for (attempts = 0; attempts < 8; attempts++) {
        /* The mapping is intentionally opened FILE_MAP_READ: use atomic aligned
           volatile loads, not InterlockedCompareExchange (which writes memory). */
        before = monitor_view->sequence;
        if (before & 1) continue;
        MemoryBarrier();
        CopyMemory(snapshot, (LPCVOID)monitor_view, sizeof(*snapshot));
        MemoryBarrier();
        after = monitor_view->sequence;
        if (before == after && !(after & 1) &&
            snapshot->magic == AIMTK_TELEMETRY_MAGIC &&
            snapshot->version == AIMTK_TELEMETRY_VERSION &&
            snapshot->struct_size >= sizeof(*snapshot))
            return TRUE;
    }
    return FALSE;
}

static void monitor_format_size(WCHAR *buffer, SIZE_T cchBuffer, ULONGLONG bytes)
{
    const WCHAR *unit = L"B";
    double value = (double)bytes;
    if (value >= 1024.0 * 1024.0 * 1024.0) {
        value /= 1024.0 * 1024.0 * 1024.0;
        unit = L"GB";
    } else if (value >= 1024.0 * 1024.0) {
        value /= 1024.0 * 1024.0;
        unit = L"MB";
    } else if (value >= 1024.0) {
        value /= 1024.0;
        unit = L"KB";
    }
    _snwprintf(buffer, cchBuffer - 1, L"%.2f %s", value, unit);
    buffer[cchBuffer - 1] = 0;
}

static void monitor_format_rate(WCHAR *buffer, SIZE_T cchBuffer, ULONGLONG bytes, ULONGLONG elapsed_ms)
{
    double rate = elapsed_ms ? ((double)bytes * 1000.0 / (double)elapsed_ms) / (1024.0 * 1024.0) : 0.0;
    _snwprintf(buffer, cchBuffer - 1, L"%.2f MB/s", rate);
    buffer[cchBuffer - 1] = 0;
}

static void monitor_update_allocation_gauge(HWND hDlg, ULONGLONG allocated_bytes, ULONGLONG capacity_bytes)
{
    WCHAR percent_text[16];
    HWND gauge;
    double percent;

    monitor_gauge_allocated_bytes = allocated_bytes;
    monitor_gauge_capacity_bytes = capacity_bytes;
    if (!capacity_bytes) {
        lstrcpyW(percent_text, L"-");
    } else {
        percent = (double)allocated_bytes * 100.0 / (double)capacity_bytes;
        if (percent > 100.0) percent = 100.0;
        _snwprintf(percent_text, _countof(percent_text) - 1, L"%.0f%%", percent);
        percent_text[_countof(percent_text) - 1] = 0;
    }
    SetDlgItemText(hDlg, ID_MON_PERCENT, percent_text);
    gauge = GetDlgItem(hDlg, ID_MON_GAUGE);
    if (gauge) InvalidateRect(gauge, NULL, TRUE);
}

static void monitor_draw_allocation_gauge(const DRAWITEMSTRUCT *draw)
{
    RECT interior, used;
    ULONGLONG allocated, capacity;
    LONG width, filled_width;

    if (!draw) return;
    interior = draw->rcItem;
    FillRect(draw->hDC, &interior, GetSysColorBrush(COLOR_3DFACE));
    DrawEdge(draw->hDC, &interior, EDGE_SUNKEN, BF_RECT);
    InflateRect(&interior, -2, -2);
    if (interior.right <= interior.left || interior.bottom <= interior.top) return;
    FillRect(draw->hDC, &interior, GetSysColorBrush(COLOR_WINDOW));

    capacity = monitor_gauge_capacity_bytes;
    if (!capacity) return;
    allocated = monitor_gauge_allocated_bytes;
    if (allocated > capacity) allocated = capacity;
    width = interior.right - interior.left;
    filled_width = (LONG)(((double)width * (double)allocated) / (double)capacity);
    if (allocated && filled_width == 0) filled_width = 1;
    if (filled_width <= 0) return;

    used = interior;
    used.right = used.left + filled_width;
    FillRect(draw->hDC, &used, GetSysColorBrush(COLOR_HIGHLIGHT));
}

static BOOL monitor_submit_resize(HWND hDlg)
{
    WCHAR mapping_name[64], resize_name[80];
    HANDLE mapping = NULL, event_handle = NULL;
    AIMTK_RAMDISK_TELEMETRY *control = NULL;
    DWORD megabytes, error = ERROR_SUCCESS;
    ULONGLONG bytes;
    LONG status;
    BOOL result = FALSE;

    megabytes = GetDlgItemInt(hDlg, ID_MON_RESIZE_MB, NULL, FALSE);
    if (!megabytes || megabytes > 1048576UL) {
        SetDlgItemText(hDlg, ID_MON_RESIZE_STATUS, L"Enter a growth value from 1 to 1048576 MB");
        return FALSE;
    }
    bytes = (ULONGLONG)megabytes * 1024ULL * 1024ULL;

    AimtkTelemetryMappingName(monitor_path, mapping_name, _countof(mapping_name));
    AimtkTelemetryResizeEventName(monitor_path, resize_name, _countof(resize_name));
    mapping = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, mapping_name);
    if (!mapping) { error = GetLastError(); goto cleanup; }
    control = (AIMTK_RAMDISK_TELEMETRY*)MapViewOfFile(mapping,
        FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(*control));
    if (!control) { error = GetLastError(); goto cleanup; }
    if (control->magic != AIMTK_TELEMETRY_MAGIC ||
        control->version != AIMTK_TELEMETRY_VERSION ||
        control->struct_size < sizeof(*control) || !control->resize_supported ||
        control->state != AIMTK_TELEMETRY_STATE_RUNNING) {
        error = ERROR_NOT_SUPPORTED;
        goto cleanup;
    }
    status = InterlockedCompareExchange(&control->resize_status, 0, 0);
    if (status == AIMTK_RESIZE_STATUS_PENDING ||
        status == AIMTK_RESIZE_STATUS_IN_PROGRESS) {
        error = ERROR_BUSY;
        goto cleanup;
    }
    event_handle = OpenEventW(EVENT_MODIFY_STATE, FALSE, resize_name);
    if (!event_handle) { error = GetLastError(); goto cleanup; }

    /* Reserve the single request slot before writing its payload. */
    if (InterlockedCompareExchange(&control->resize_status,
            AIMTK_RESIZE_STATUS_PENDING, status) != status) {
        error = ERROR_BUSY;
        goto cleanup;
    }
    InterlockedExchange64(&control->resize_request_bytes, (LONG64)bytes);
    control->resize_error = ERROR_SUCCESS;
    MemoryBarrier();
    if (!SetEvent(event_handle)) {
        error = GetLastError();
        InterlockedExchange(&control->resize_status, AIMTK_RESIZE_STATUS_FAILED);
        control->resize_error = error;
        goto cleanup;
    }
    SetDlgItemText(hDlg, ID_MON_RESIZE_STATUS, L"Resize request queued");
    result = TRUE;

cleanup:
    if (error != ERROR_SUCCESS) {
        WCHAR message[96];
        _snwprintf(message, _countof(message) - 1,
            error == ERROR_BUSY ? L"A resize request is already active" : L"Resize request failed (error %lu)", error);
        message[_countof(message) - 1] = 0;
        SetDlgItemText(hDlg, ID_MON_RESIZE_STATUS, message);
    }
    if (control) UnmapViewOfFile(control);
    if (event_handle) CloseHandle(event_handle);
    if (mapping) CloseHandle(mapping);
    return result;
}

static void monitor_update_dialog(HWND hDlg)
{
    AIMTK_RAMDISK_TELEMETRY snapshot;
    WCHAR text[160], numa_text[80];
    ULONGLONG now, elapsed, read_delta, write_delta, age;
    const WCHAR *status, *method, *reclamation;
    BOOL resize_enabled;

    if (!monitor_view && !monitor_open_mapping()) {
        monitor_update_allocation_gauge(hDlg, 0, 0);
        SetDlgItemText(hDlg, ID_MON_TARGET, monitor_path[0] ? monitor_path : L"(not selected)");
        SetDlgItemText(hDlg, ID_MON_STATUS, L"No telemetry: select a running dynamic RAM disk");
        SetDlgItemText(hDlg, ID_MON_CAPACITY, L"-");
        SetDlgItemText(hDlg, ID_MON_ALLOCATED, L"-");
        SetDlgItemText(hDlg, ID_MON_PEAK, L"-");
        SetDlgItemText(hDlg, ID_MON_AVAILABLE, L"-");
        SetDlgItemText(hDlg, ID_MON_READ_RATE, L"-");
        SetDlgItemText(hDlg, ID_MON_WRITE_RATE, L"-");
        SetDlgItemText(hDlg, ID_MON_TOTAL_READ, L"-");
        SetDlgItemText(hDlg, ID_MON_TOTAL_WRITE, L"-");
        SetDlgItemText(hDlg, ID_MON_TRIM, L"-");
        SetDlgItemText(hDlg, ID_MON_OTHER, L"-");
        SetDlgItemText(hDlg, ID_MON_FAILURES, L"-");
        SetDlgItemText(hDlg, ID_MON_WARNINGS, L"-");
        SetDlgItemText(hDlg, ID_MON_METHOD, L"-");
        SetDlgItemText(hDlg, ID_MON_RECLAIM, L"-");
        SetDlgItemText(hDlg, ID_MON_NUMA, L"-");
        SetDlgItemText(hDlg, ID_MON_MAX_READ, L"-");
        SetDlgItemText(hDlg, ID_MON_MAX_WRITE, L"-");
        SetDlgItemText(hDlg, ID_MON_RESIZE_STATUS, L"Resize requires a running dynamic NTFS RAM disk");
        EnableWindow(GetDlgItem(hDlg, ID_MON_RESIZE_MB), FALSE);
        EnableWindow(GetDlgItem(hDlg, ID_MON_RESIZE_GO), FALSE);
        return;
    }

    SetDlgItemText(hDlg, ID_MON_TARGET, monitor_path);
    if (!monitor_read_snapshot(&snapshot)) {
        SetDlgItemText(hDlg, ID_MON_STATUS, L"Telemetry update in progress; retrying");
        monitor_update_allocation_gauge(hDlg, monitor_gauge_allocated_bytes, monitor_gauge_capacity_bytes);
        return;
    }

    now = GetTickCount64();
    age = now >= snapshot.last_update_tick_ms ? now - snapshot.last_update_tick_ms : 0;
    if (age > 2500)
        status = L"Stale telemetry: worker not updating";
    else if (snapshot.state == AIMTK_TELEMETRY_STATE_RUNNING)
        status = L"Running";
    else if (snapshot.state == AIMTK_TELEMETRY_STATE_FAILED)
        status = L"RamDyn reported a critical memory/I/O error";
    else
        status = L"Initializing";
    SetDlgItemText(hDlg, ID_MON_STATUS, status);
    resize_enabled = snapshot.resize_supported &&
        snapshot.state == AIMTK_TELEMETRY_STATE_RUNNING &&
        age <= 2500 &&
        snapshot.resize_status != AIMTK_RESIZE_STATUS_PARTIAL &&
        snapshot.resize_status != AIMTK_RESIZE_STATUS_PENDING &&
        snapshot.resize_status != AIMTK_RESIZE_STATUS_IN_PROGRESS;
    EnableWindow(GetDlgItem(hDlg, ID_MON_RESIZE_MB), resize_enabled);
    EnableWindow(GetDlgItem(hDlg, ID_MON_RESIZE_GO), resize_enabled);
    if (snapshot.resize_status == AIMTK_RESIZE_STATUS_PENDING)
        SetDlgItemText(hDlg, ID_MON_RESIZE_STATUS, L"Resize request queued");
    else if (snapshot.resize_status == AIMTK_RESIZE_STATUS_IN_PROGRESS)
        SetDlgItemText(hDlg, ID_MON_RESIZE_STATUS, L"Extending disk, partition and NTFS volume...");
    else if (snapshot.resize_status == AIMTK_RESIZE_STATUS_SUCCEEDED)
        SetDlgItemText(hDlg, ID_MON_RESIZE_STATUS, L"Resize completed");
    else if (snapshot.resize_status == AIMTK_RESIZE_STATUS_PARTIAL) {
        _snwprintf(text, _countof(text) - 1,
            L"Partial resize (error %lu). Further growth is disabled; recover the disk/partition/NTFS layout before proceeding.",
            snapshot.resize_error);
        text[_countof(text) - 1] = 0;
        SetDlgItemText(hDlg, ID_MON_RESIZE_STATUS, text);
    } else if (snapshot.resize_status == AIMTK_RESIZE_STATUS_FAILED) {
        _snwprintf(text, _countof(text) - 1, L"Resize failed (%lu)", snapshot.resize_error);
        text[_countof(text) - 1] = 0;
        SetDlgItemText(hDlg, ID_MON_RESIZE_STATUS, text);
    } else if (!snapshot.resize_supported && snapshot.state == AIMTK_TELEMETRY_STATE_RUNNING) {
        SetDlgItemText(hDlg, ID_MON_RESIZE_STATUS, L"Growth requires a dynamic NTFS RAM disk");
    } else if (snapshot.resize_status == AIMTK_RESIZE_STATUS_IDLE) {
        SetDlgItemText(hDlg, ID_MON_RESIZE_STATUS, L"Growth extends the disk, partition and NTFS volume");
    }

    monitor_format_size(text, _countof(text), snapshot.disk_size_bytes);
    SetDlgItemText(hDlg, ID_MON_CAPACITY, text);
    monitor_format_size(text, _countof(text), snapshot.allocated_bytes);
    SetDlgItemText(hDlg, ID_MON_ALLOCATED, text);
    monitor_update_allocation_gauge(hDlg, snapshot.allocated_bytes, snapshot.disk_size_bytes);
    if (snapshot.lifetime_stats_available) monitor_format_size(text, _countof(text), snapshot.lifetime_peak_allocated_bytes);
    else lstrcpyW(text, L"Not persisted");
    SetDlgItemText(hDlg, ID_MON_PEAK, text);
    monitor_format_size(text, _countof(text), snapshot.system_available_bytes);
    SetDlgItemText(hDlg, ID_MON_AVAILABLE, text);

    if (monitor_previous_tick && now > monitor_previous_tick) {
        elapsed = now - monitor_previous_tick;
        read_delta = snapshot.read_bytes_total >= monitor_previous_read ? snapshot.read_bytes_total - monitor_previous_read : 0;
        write_delta = snapshot.write_bytes_total >= monitor_previous_write ? snapshot.write_bytes_total - monitor_previous_write : 0;
        monitor_format_rate(text, _countof(text), read_delta, elapsed);
        SetDlgItemText(hDlg, ID_MON_READ_RATE, text);
        monitor_format_rate(text, _countof(text), write_delta, elapsed);
        SetDlgItemText(hDlg, ID_MON_WRITE_RATE, text);
    } else {
        SetDlgItemText(hDlg, ID_MON_READ_RATE, L"-");
        SetDlgItemText(hDlg, ID_MON_WRITE_RATE, L"-");
    }
    monitor_previous_read = snapshot.read_bytes_total;
    monitor_previous_write = snapshot.write_bytes_total;
    monitor_previous_tick = now;

    if (snapshot.lifetime_stats_available) {
        monitor_format_size(text, _countof(text), snapshot.lifetime_read_bytes);
        SetDlgItemText(hDlg, ID_MON_TOTAL_READ, text);
        monitor_format_size(text, _countof(text), snapshot.lifetime_write_bytes);
        SetDlgItemText(hDlg, ID_MON_TOTAL_WRITE, text);
        monitor_format_rate(text, _countof(text), snapshot.lifetime_max_read_bytes_per_sec, 1000);
        SetDlgItemText(hDlg, ID_MON_MAX_READ, text);
        monitor_format_rate(text, _countof(text), snapshot.lifetime_max_write_bytes_per_sec, 1000);
        SetDlgItemText(hDlg, ID_MON_MAX_WRITE, text);
    } else {
        SetDlgItemText(hDlg, ID_MON_TOTAL_READ, L"Not persisted");
        SetDlgItemText(hDlg, ID_MON_TOTAL_WRITE, L"Not persisted");
        SetDlgItemText(hDlg, ID_MON_MAX_READ, L"Not persisted");
        SetDlgItemText(hDlg, ID_MON_MAX_WRITE, L"Not persisted");
    }
    monitor_format_size(text, _countof(text), snapshot.trim_reclaimed_bytes);
    SetDlgItemText(hDlg, ID_MON_TRIM, text);
    monitor_format_size(text, _countof(text), snapshot.other_released_bytes);
    SetDlgItemText(hDlg, ID_MON_OTHER, text);

    _snwprintf(text, _countof(text) - 1, L"%llu", snapshot.allocation_failures);
    SetDlgItemText(hDlg, ID_MON_FAILURES, text);
    _snwprintf(text, _countof(text) - 1, L"%llu", snapshot.low_memory_warnings);
    SetDlgItemText(hDlg, ID_MON_WARNINGS, text);

    method = snapshot.allocation_method == 1 ? L"AWE physical" :
             snapshot.allocation_method == 2 ? L"Large pages" : L"Virtual memory";
    reclamation = snapshot.reclamation_method == 1 ? L"TRIM / UNMAP" :
                  snapshot.reclamation_method == 2 ? L"Background cleanup" : L"None";
    SetDlgItemText(hDlg, ID_MON_METHOD, method);
    SetDlgItemText(hDlg, ID_MON_RECLAIM, reclamation);
    if (snapshot.numa_policy == 1)
        lstrcpyW(numa_text, L"Automatic local-node preference");
    else if (snapshot.numa_policy == 2)
        _snwprintf(numa_text, _countof(numa_text) - 1, L"NUMA node %lu (preferred)", snapshot.numa_preferred_node);
    else
        lstrcpyW(numa_text, L"Windows default");
    numa_text[_countof(numa_text) - 1] = 0;
    SetDlgItemText(hDlg, ID_MON_NUMA, numa_text);
}

static void sync_status_value_name(LPCWSTR suffix, LPWSTR value_name, size_t value_name_count)
{
	WCHAR param_name[64], selected_mount_point[MAX_PATH], profile_mount_point[MAX_PATH];
	DWORD data_size;
	int i;

	if (use_mount_point && mount_point[0]) {
		lstrcpynW(selected_mount_point, mount_point, _countof(selected_mount_point));
		PathRemoveBackslash(selected_mount_point);
		param_name[1] = '_';
		lstrcpyW(&param_name[2], L"RDMountPoint");
		for (i = 0; i < 10; i++) {
			param_name[0] = (WCHAR)(L'0' + i);
			data_size = sizeof profile_mount_point;
			if (RegQueryValueExW(registry_key, param_name, NULL, NULL,
				(BYTE*)profile_mount_point, &data_size) == ERROR_SUCCESS) {
				profile_mount_point[_countof(profile_mount_point) - 1] = 0;
				PathRemoveBackslash(profile_mount_point);
				if (!lstrcmpiW(selected_mount_point, profile_mount_point)) {
					_snwprintf(value_name, value_name_count - 1, L"%c_%s", param_name[0], suffix);
					value_name[value_name_count - 1] = 0;
					return;
				}
			}
		}
	}
	lstrcpynW(value_name, suffix, (int)value_name_count);
}

static void update_sync_status_dialog(HWND hDlg)
{
	DWORD status = 0, error = 0, interrupted = 0, data_size;
	ULONGLONG last_success = 0, files = 0, bytes = 0;
	WCHAR text[240], date_text[64], time_text[64], value_name[64];
	FILETIME ft, local_ft;
	SYSTEMTIME st;

	sync_status_value_name(L"SyncStatus", value_name, _countof(value_name));
	data_size = sizeof status;
	RegQueryValueExW(registry_key, value_name, NULL, NULL, (BYTE*)&status, &data_size);
	sync_status_value_name(L"SyncLastError", value_name, _countof(value_name));
	data_size = sizeof error;
	RegQueryValueExW(registry_key, value_name, NULL, NULL, (BYTE*)&error, &data_size);
	sync_status_value_name(L"SyncInterrupted", value_name, _countof(value_name));
	data_size = sizeof interrupted;
	RegQueryValueExW(registry_key, value_name, NULL, NULL, (BYTE*)&interrupted, &data_size);
	sync_status_value_name(L"SyncLastSuccess", value_name, _countof(value_name));
	data_size = sizeof last_success;
	RegQueryValueExW(registry_key, value_name, NULL, NULL, (BYTE*)&last_success, &data_size);
	sync_status_value_name(L"SyncFilesCopied", value_name, _countof(value_name));
	data_size = sizeof files;
	RegQueryValueExW(registry_key, value_name, NULL, NULL, (BYTE*)&files, &data_size);
	sync_status_value_name(L"SyncBytesCopied", value_name, _countof(value_name));
	data_size = sizeof bytes;
	RegQueryValueExW(registry_key, value_name, NULL, NULL, (BYTE*)&bytes, &data_size);

	if (status == 1) lstrcpyW(text, L"Last synchronization: In progress");
	else if (status == 2) lstrcpyW(text, L"Last synchronization: Successful");
	else if (status == 3) _snwprintf(text, _countof(text) - 1, L"Last synchronization: Failed (Windows error %lu)", error);
	else lstrcpyW(text, L"Last synchronization: No completed run recorded");
	text[_countof(text) - 1] = 0;
	if (interrupted) lstrcatW(text, L" | Previous attempt was interrupted");
	if (last_success) {
		ULARGE_INTEGER value;
		value.QuadPart = last_success;
		ft.dwLowDateTime = value.LowPart;
		ft.dwHighDateTime = value.HighPart;
		if (FileTimeToLocalFileTime(&ft, &local_ft) && FileTimeToSystemTime(&local_ft, &st) &&
			GetDateFormatW(LOCALE_USER_DEFAULT, DATE_SHORTDATE, &st, NULL, date_text, _countof(date_text)) &&
			GetTimeFormatW(LOCALE_USER_DEFAULT, 0, &st, NULL, time_text, _countof(time_text))) {
			lstrcatW(text, L" | Last success: ");
			lstrcatW(text, date_text);
			lstrcatW(text, L" ");
			lstrcatW(text, time_text);
		}
	}
	_snwprintf(TTip_txt, _countof(TTip_txt) - 1, L"%s | Files: %llu | Data: %llu bytes", text, files, bytes);
	TTip_txt[_countof(TTip_txt) - 1] = 0;
	SetDlgItemTextW(hDlg, ID_SYNC_STATUS, TTip_txt);
}

static void reg_set_dword(WCHAR *name, DWORD *value)
{
	RegSetValueEx(registry_key, name, 0, REG_DWORD, (void*)value, sizeof(DWORD));
}

static long reg_query_dword(WCHAR *name, DWORD *value)
{
	DWORD data_size = sizeof(DWORD);

	return RegQueryValueEx(registry_key, name, NULL, NULL, (void*)value, &data_size);
}

static long param_reg_query_dword(WCHAR *name, DWORD *value)
{
	wcscpy(&key_name[2], name);
	return reg_query_dword(key_name, value);
}

static BOOL is_faststartup_enabled()
{
	HKEY reg_key;
	DWORD value = 0, data_size = sizeof value;

	reg_query_dword(L"DlgFlags", &value);
	if (value & FLAG_FASTSTARTUP) return FALSE;
	if (!PathFileExists(L"C:\\hiberfil.sys") && GetLastError() == ERROR_FILE_NOT_FOUND) return FALSE;
	if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Power", 0, KEY_QUERY_VALUE, &reg_key) != ERROR_SUCCESS) return FALSE;
	value = 0;
	RegQueryValueEx(reg_key, L"HiberbootEnabled", NULL, NULL, (void*)&value, &data_size);
	RegCloseKey(reg_key);
	return value;
}

static BOOL is_trim_enabled()
{
	HKEY reg_key;
	DWORD value = 1, data_size = sizeof value;

	if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SYSTEM\\CurrentControlSet\\Control\\FileSystem", 0, KEY_QUERY_VALUE, &reg_key) != ERROR_SUCCESS) return FALSE;
	RegQueryValueEx(reg_key, L"DisableDeleteNotification", NULL, NULL, (void*)&value, &data_size);
	RegCloseKey(reg_key);
	return !value;
}

static void circ_draw(HWND h_wnd)
{
	HDC hdc;
	PAINTSTRUCT paint;
	HBRUSH brush;

	hdc = BeginPaint(h_wnd, &paint);
	brush = CreateSolidBrush(color);
	SelectObject(hdc, brush);
	Ellipse(hdc, circle.left, circle.top, circle.right, circle.bottom);
	DeleteObject(brush);
	EndPaint(h_wnd, &paint);
}

static void notif(COLORREF c, WCHAR *text)
{
	int i;

	color = c;
	for (i = 1; i <= 3; i++) {
		RedrawWindow(hwnd[i], &circle, NULL, RDW_INVALIDATE);
		SetDlgItemText(hwnd[i], ID_TEXT1, text);
	}
}

static HWND add_tooltip(TOOLINFO *ti)
{
	HWND hwnd_ctrl;

	ti->cbSize = sizeof(TOOLINFO);
	hwnd_ctrl = ti->uId == ID_COMBO4 ? combo4.hwndItem : GetDlgItem(ti->hwnd, ti->uId);
	ti->lpszText = LPSTR_TEXTCALLBACK;

	if (ttip_on_disabled_ctrl) {
		ti->uFlags = TTF_SUBCLASS;
		GetWindowRect(hwnd_ctrl, &ti->rect);
		ScreenToClient(ti->hwnd, (LPPOINT)&ti->rect);
		ScreenToClient(ti->hwnd, ((LPPOINT)&ti->rect) + 1);
		SendMessage(hTTip, TTM_ADDTOOL, 0, (LPARAM)ti);
	}

	ti->uFlags = TTF_IDISHWND | TTF_SUBCLASS;
	ti->uId = (UINT_PTR)hwnd_ctrl;
	SendMessage(hTTip, TTM_ADDTOOL, 0, (LPARAM)ti);

	return hwnd_ctrl;
}

static void remove_reg_param(WCHAR item_to_remove)
{
	WCHAR param_name[64];
	int i;

	param_name[0] = item_to_remove;
	param_name[1] = '_';
	for (i = 0; i < _countof(param_list); i++) {
		wcscpy(&param_name[2], param_list[i]);
		RegDeleteValue(registry_key, param_name);
	}
	for (i = 0; i < _countof(param_list_sync); i++) {
		wcscpy(&param_name[2], param_list_sync[i]);
		RegDeleteValue(registry_key, param_name);
	}
	for (i = 0; i < _countof(param_list_sync_status); i++) {
		wcscpy(&param_name[2], param_list_sync_status[i]);
		RegDeleteValue(registry_key, param_name);
		if (item_to_remove == wanted_drive)
			RegDeleteValue(registry_key, param_list_sync_status[i]);
	}
}

static BOOL copy_list_param(WCHAR *param_name, BOOL copy_sync)
{
	WCHAR **list = copy_sync ? param_list_sync : param_list;
	BYTE data[AIMTK_AUTO_FOLDER_LIST_MAX_CHARS * sizeof(WCHAR)];
	DWORD data_size, type;
	LONG result;
	int i, j;

	j = copy_sync ? _countof(param_list_sync) : _countof(param_list);
	for (i = 0; i < j; i++) {
		wcscpy(&param_name[2], list[i]);
		data_size = sizeof data;
		if (!copy_sync && !wcscmp(list[i], L"NumaNode")) {
			type = REG_DWORD;
			memcpy(data, &numa_node, sizeof numa_node);
			result = ERROR_SUCCESS;
		} else if (!copy_sync && !wcscmp(list[i], L"AutoFolders")) {
            type = REG_SZ;
            data_size = (DWORD)((wcslen(auto_folders) + 1) * sizeof(WCHAR));
            CopyMemory(data, auto_folders, data_size);
            result = ERROR_SUCCESS;
        } else
            result = RegQueryValueExW(registry_key, list[i], NULL, &type, data, &data_size);
		if (result == ERROR_FILE_NOT_FOUND) {
			RegDeleteValueW(registry_key, param_name);
			continue;
		}
		if (result != ERROR_SUCCESS) return FALSE;
		if (RegSetValueExW(registry_key, param_name, 0, type, data, data_size) != ERROR_SUCCESS)
			return FALSE;
	}
	return TRUE;
}

static BOOL is_AIM_device(WCHAR *mp)
{
	HANDLE h;
	DEVICE_NUMBER dn;
	BYTE port_number;
	DWORD n_items;
	BOOL result;

	h = (HANDLE)ImScsiOpenDeviceByMountPoint(mp, GENERIC_READ);
	result = ImScsiGetDeviceNumbersForVolumeEx(h, &dn, &port_number, 1, &n_items);
	CloseHandle(h);
	return result;
}

__declspec(noreturn) static void configure_services_and_exit()
{
	BOOL RD_found, sync_found;
	SERVICE_DESCRIPTION svc_description;
	SERVICE_PRESHUTDOWN_INFO svc_preshutdown_info;
	QUERY_SERVICE_CONFIG *qsc;
	DWORD dw;

	RD_found = mount_current;
	sync_found = (reg_sync_flags & 0x11 || sync_interval) && reg_image_file;
	key_name[1] = '_';
	for (key_name[0] = '0'; key_name[0] <= 'Z'; key_name[0] == '9' ? key_name[0] = 'A' : key_name[0]++) {
		if (param_reg_query_dword(L"Awealloc", &dw) == ERROR_SUCCESS) RD_found = TRUE;
		if (param_reg_query_dword(L"SyncFlags", &dw) == ERROR_SUCCESS && (dw & 0x11)) sync_found = TRUE;
		if (param_reg_query_dword(L"SyncInterval", &dw) == ERROR_SUCCESS &&
			(dw == 5 || dw == 15 || dw == 30 || dw == 60)) sync_found = TRUE;
	}

	if (!RD_found) DeleteService(h_svc);
	CloseServiceHandle(h_svc);

	h_svc = OpenService(h_scman, L"AIMtk-svc", SERVICE_CHANGE_CONFIG | SERVICE_START | SERVICE_STOP | DELETE);
	if (sync_found) {
		if (h_svc) {
			ChangeServiceConfig(h_svc, SERVICE_WIN32_OWN_PROCESS, SERVICE_NO_CHANGE, SERVICE_ERROR_NORMAL, hlp_svc_path, NULL, NULL, L"phdskmnt\0", NULL, NULL, NULL);
			svc_description.lpDescription = L"Service used for periodic, shutdown, and suspend-time RAM-disk synchronization.";
			ChangeServiceConfig2(h_svc, SERVICE_CONFIG_DESCRIPTION, &svc_description);
			svc_preshutdown_info.dwPreshutdownTimeout = 3600000;
			ChangeServiceConfig2(h_svc, SERVICE_CONFIG_PRESHUTDOWN_INFO, &svc_preshutdown_info);
		} else {
			h_svc = CreateService(h_scman, L"AIMtk-svc", L"AIM Toolkit helper service", SERVICE_CHANGE_CONFIG | SERVICE_START, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
								  hlp_svc_path, NULL, NULL, L"phdskmnt\0", NULL, NULL);
			if (h_svc) {
				svc_description.lpDescription = L"Service used for periodic, shutdown, and suspend-time RAM-disk synchronization.";
				ChangeServiceConfig2(h_svc, SERVICE_CONFIG_DESCRIPTION, &svc_description);
				svc_preshutdown_info.dwPreshutdownTimeout = 3600000;
				ChangeServiceConfig2(h_svc, SERVICE_CONFIG_PRESHUTDOWN_INFO, &svc_preshutdown_info);
			} else
				MessageBox(NULL, t[MSG_24], L"AIM Toolkit", MB_ICONERROR);
		}
		if (h_svc) StartService(h_svc, 0, NULL);
	} else if (h_svc) {
		ControlService(h_svc, SERVICE_CONTROL_STOP, &SvcStatus);
		DeleteService(h_svc);
	}

	// Shell Hardware Detection
	dw = 0;
	reg_query_dword(L"RunShellHWDetection", &dw);
	if (dw) {
		if (!RD_found) {
			ChangeServiceConfig(h_ShellHWDetection, SERVICE_NO_CHANGE, SERVICE_AUTO_START, SERVICE_NO_CHANGE, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
			RegDeleteValue(registry_key, L"RunShellHWDetection");
		}
	} else {
		if (RD_found) {
			qsc = VirtualAlloc(NULL, 8192, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
			QueryServiceConfig(h_ShellHWDetection, qsc, 8192, &dw);
			if (qsc->dwStartType == SERVICE_AUTO_START) {
				ChangeServiceConfig(h_ShellHWDetection, SERVICE_NO_CHANGE, SERVICE_DEMAND_START, SERVICE_NO_CHANGE, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
				dw = 1;
				reg_set_dword(L"RunShellHWDetection", &dw);
			}
		}
	}
	if (ss_ShellHWDetection.dwCurrentState == SERVICE_RUNNING) {
		ShellHWDetection_ok_to_run = TRUE;
		StartService(h_ShellHWDetection, 0, NULL);
	}

	CloseServiceHandle(h_svc);
	CloseServiceHandle(h_ShellHWDetection);
	CloseServiceHandle(h_scman);

	ExitProcess(0);
}

static void load_mount_point()
{
	DWORD data_size;
	WCHAR param_name[64], path[MAX_PATH];

	SendDlgItemMessage(hwnd[2], ID_COMBO4, CB_RESETCONTENT, 0, 0);
	param_name[1] = '_';
	wcscpy(&param_name[2], L"RDMountPoint");
	for (param_name[0] = '0'; param_name[0] <= '9'; param_name[0]++) {
		data_size = sizeof path;
		if (RegQueryValueEx(registry_key, param_name, NULL, NULL, (void*)&path, &data_size) == ERROR_SUCCESS)
			SendDlgItemMessage(hwnd[2], ID_COMBO4, CB_ADDSTRING, 0, (LPARAM)path);
	}
	SetDlgItemText(hwnd[2], ID_COMBO4, mount_point);
	EnableWindow(hwnd_pbutton7, is_AIM_device(mount_point));
}

static void delete_reparse_point(WCHAR *path)
{
	WCHAR path_with_bs[MAX_PATH + 2];

	PathAddBackslash(wcscpy(path_with_bs, path));
	DeleteVolumeMountPoint(path_with_bs);
}

static void remove_mount_point()
{
	DWORD data_size;
	WCHAR cmd_line[MAX_PATH + 20];
	WCHAR param_name[64];

	_snwprintf(cmd_line, _countof(cmd_line), L"aim_ll -D -m \"%s\"", mount_point);
	start_process(cmd_line, TRUE);
	delete_reparse_point(mount_point);
	param_name[1] = '_';
	wcscpy(&param_name[2], L"RDMountPoint");
	for (param_name[0] = '0'; param_name[0] <= '9'; param_name[0]++) {
		data_size = sizeof cmd_line;
		if (RegQueryValueEx(registry_key, param_name, NULL, NULL, (void*)&cmd_line, &data_size) == ERROR_SUCCESS && !wcscmp(cmd_line, mount_point))
			remove_reg_param(param_name[0]);
	}
}

static VOID __stdcall ShellHWDetection_callback(PVOID pParameter)
{
	SERVICE_STATUS ss;

	if (!ShellHWDetection_ok_to_run)
		ControlService(h_ShellHWDetection, SERVICE_CONTROL_STOP, &ss);
	ss_ShellHWDetection.dwCurrentState = SERVICE_RUNNING;
}

static DWORD __stdcall UnmountDrive(LPVOID lpParam)
{
	WCHAR cmd_line[24];

	notif(RGB(255, 255, 0), t[MSG_26]);
	_snwprintf(cmd_line, _countof(cmd_line), L"AIMtk-Dlg RM %s", drive_select);
	start_process(cmd_line, TRUE);
	if (!PathFileExists(drive_select)) {
		EnableWindow(hwnd_pbutton3, FALSE);
		SetFocus(hwnd[1]);
		if (drive_select[0] == wanted_drive) {
			mount_current = FALSE;
			reg_set_dword(L"RDMountCurrent", &mount_current);
		}
		remove_reg_param(drive_select[0]);
	}
	init1_ok = apply_ok = TRUE;
	notif(RGB(0, 255, 0), t[MSG_25]);
	return 0;
}

static DWORD __stdcall UnmountMP(LPVOID lpParam)
{
	notif(RGB(255, 255, 0), t[MSG_26]);
	remove_mount_point();
	load_mount_point();
	SetFocus(hwnd[2]);
	init2_ok = apply_ok = TRUE;
	notif(RGB(0, 255, 0), t[MSG_25]);
	return 0;
}

static BOOL SeLockMemoryPrivilege_required()
{
	WCHAR privilege_name[] = L"SeLockMemoryPrivilege";
	HANDLE token = INVALID_HANDLE_VALUE;
	TOKEN_PRIVILEGES tok_priv;
	LSA_HANDLE lsa_h = INVALID_HANDLE_VALUE;
	LSA_OBJECT_ATTRIBUTES lsa_oa = {};
	unsigned char sid[SECURITY_MAX_SID_SIZE];
	DWORD sid_size = sizeof sid;
	LSA_UNICODE_STRING lsa_str = {sizeof privilege_name - sizeof(WCHAR), sizeof privilege_name, privilege_name};

	if (!dynamic || !awealloc) return FALSE;
	tok_priv.PrivilegeCount = 1;
	tok_priv.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
	if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &token) &&
		LookupPrivilegeValue(NULL, privilege_name, &tok_priv.Privileges[0].Luid) &&
		AdjustTokenPrivileges(token, FALSE, &tok_priv, 0, NULL, NULL) && GetLastError() == ERROR_SUCCESS) {
		CloseHandle(token);
		return FALSE;
	}
	CloseHandle(token);
	if (MessageBox(hwnd[0], t[DYNAWE_1], L"AIM Toolkit", MB_OKCANCEL | MB_ICONWARNING) == IDOK) {
		if (CreateWellKnownSid(WinBuiltinAdministratorsSid, NULL, (SID*)sid, &sid_size) &&
			LsaOpenPolicy(NULL, &lsa_oa, POLICY_LOOKUP_NAMES, &lsa_h) == STATUS_SUCCESS &&
			LsaAddAccountRights(lsa_h, (SID*)sid, &lsa_str, 1) == STATUS_SUCCESS) {
			if (MessageBox(hwnd[0], t[DYNAWE_2], L"AIM Toolkit", MB_YESNO | MB_ICONWARNING) == IDYES)
				ExitWindowsEx(EWX_LOGOFF, SHTDN_REASON_MAJOR_OPERATINGSYSTEM | SHTDN_REASON_MINOR_RECONFIG | SHTDN_REASON_FLAG_PLANNED);
		} else {
			MessageBox(hwnd[0], t[DYNAWE_3], L"AIM Toolkit", MB_ICONERROR);
			notif(RGB(255, 0, 0), t[DYNAWE_3]);
		}
		LsaClose(lsa_h);
	}
	return TRUE;
}

static DWORD __stdcall SyncThread(LPVOID lpParam)
{
	WCHAR cmd_line[] = L"AIMtk-svc SYNC";
	DWORD result;

	notif(RGB(255, 255, 0), t[MSG_27]);
	result = start_process(cmd_line, TRUE);
	init1_ok = init2_ok = init3_ok = apply_ok = TRUE;
	if (result == ERROR_SUCCESS)
		notif(RGB(0, 255, 0), t[MSG_25]);
	else {
		notif(RGB(255, 0, 0), L"Synchronization failed. Check the last error shown on the Data tab.");
		MessageBox(hwnd[0], L"Synchronization failed. The Data tab shows the Windows error code and last successful synchronization time.", L"AIM Toolkit", MB_ICONERROR);
	}
	return result;
}

static INT_PTR __stdcall VarProc(HWND hDlg, UINT Msg, WPARAM wParam, LPARAM lParam)
{
	HKEY reg_key;
	DWORD data_size;
	HANDLE h;
	WIN32_FIND_DATA FindFileData;
	WCHAR path[MAX_PATH + 8];
	struct {REPARSE_DATA_BUFFER rdb; WCHAR path[2 * MAX_PATH + 2];} reparse_buf;
	UNICODE_STRING nt_path;
	WCHAR *error_msg;
	int i;

	switch (Msg)
	{
		case WM_INITDIALOG:
			SendMessage(hDlg, WM_SETICON, ICON_SMALL, (LPARAM)hIcon);

			// set localized strings
			if (t[0]) {
				SetDlgItemText(hDlg, ID_RB1, t[TEMP_1]);
				SetDlgItemText(hDlg, ID_TEXT1, t[TEMP_2]);
				SetDlgItemText(hDlg, ID_TEXT2, t[TEMP_3]);
				SetDlgItemText(hDlg, ID_PBUTTON1, t[TEMP_4]);
				SetDlgItemText(hDlg, ID_RB2, t[TEMP_5]);
				SetDlgItemText(hDlg, ID_TEXT3, t[TEMP_6]);
				SetDlgItemText(hDlg, ID_TEXT4, t[TEMP_7]);
				SetDlgItemText(hDlg, ID_PBUTTON2, t[TEMP_8]);
				SetDlgItemText(hDlg, IDOK, t[TEMP_9]);
				SetDlgItemText(hDlg, IDCANCEL, t[TEMP_10]);
			}

			for (i = ID_EDIT1; i <= ID_EDIT5; i++)
				SendDlgItemMessage(hDlg, i, EM_SETLIMITTEXT, MAX_PATH, 0);

			path[_countof(path) - 1] = 0;
			RegOpenKeyExA(HKEY_CURRENT_USER, "Environment", 0, KEY_QUERY_VALUE, &reg_key);
			data_size = sizeof path;
			if (RegQueryValueEx(reg_key, L"TMP", NULL, NULL, (void*)&path, &data_size) == ERROR_SUCCESS)
				SetDlgItemText(hDlg, ID_EDIT1, path);
			RegCloseKey(reg_key);

			FindClose(h = FindFirstFile(path, &FindFileData));
			if (h != INVALID_HANDLE_VALUE && FindFileData.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT && FindFileData.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT) {
				CheckRadioButton(hDlg, ID_RB1, ID_RB2, ID_RB2);
				SetDlgItemText(hDlg, ID_EDIT4, path);
				h = CreateFile(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
				ZeroMemory(&reparse_buf, sizeof reparse_buf);
				DeviceIoControl(h, FSCTL_GET_REPARSE_POINT, NULL, 0, &reparse_buf, sizeof reparse_buf, &data_size, NULL);
				CloseHandle(h);
				SetDlgItemText(hDlg, ID_EDIT5, reparse_buf.rdb.MountPointReparseBuffer.PathBuffer + (reparse_buf.rdb.MountPointReparseBuffer.PrintNameOffset >> 1));
			} else {
				CheckRadioButton(hDlg, ID_RB1, ID_RB2, ID_RB1);
				SHGetFolderPath(NULL, CSIDL_COMMON_APPDATA, NULL, SHGFP_TYPE_CURRENT, path);
				wcscat(path, L"\\Temp");
				SetDlgItemText(hDlg, ID_EDIT4, path);
				_snwprintf(path, _countof(path) - 1, L"%s\\Temp", drive_select);
				SetDlgItemText(hDlg, ID_EDIT5, path);
			}

			RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment", 0, KEY_QUERY_VALUE, &reg_key);
			data_size = sizeof path;
			if (RegQueryValueEx(reg_key, L"TMP", NULL, NULL, (void*)&path, &data_size) == ERROR_SUCCESS)
				SetDlgItemText(hDlg, ID_EDIT2, path);
			RegCloseKey(reg_key);

			_snwprintf(path, _countof(path) - 1, L"%s\\Temp", drive_select);
			SetDlgItemText(hDlg, ID_EDIT3, path);

			return TRUE;

		case WM_COMMAND:
			if (LOWORD(wParam) == ID_PBUTTON1) {
				GetDlgItemText(hDlg, ID_EDIT3, path, _countof(path));
				SetDlgItemText(hDlg, ID_EDIT1, path);
				SetDlgItemText(hDlg, ID_EDIT2, path);
			}

			if (LOWORD(wParam) == ID_PBUTTON2) {
				RegOpenKeyExA(HKEY_USERS, ".DEFAULT\\Environment", 0, KEY_QUERY_VALUE, &reg_key);
				data_size = sizeof path;
				if (RegQueryValueEx(reg_key, L"TMP", NULL, NULL, (void*)&path, &data_size) == ERROR_SUCCESS)
					SetDlgItemText(hDlg, ID_EDIT1, path);
				RegCloseKey(reg_key);
				SetDlgItemText(hDlg, ID_EDIT2, L"%SystemRoot%\\TEMP");
				CheckRadioButton(hDlg, ID_RB1, ID_RB2, ID_RB1);
			}

			if (LOWORD(wParam) == IDOK) {
				if (IsDlgButtonChecked(hDlg, ID_RB1)) {
					RegOpenKeyExA(HKEY_CURRENT_USER, "Environment", 0, KEY_SET_VALUE, &reg_key);
					GetDlgItemText(hDlg, ID_EDIT1, path, _countof(path));
					RegSetValueEx(reg_key, L"TEMP", 0, REG_EXPAND_SZ, (void*)&path, (wcslen(path) + 1) * sizeof(WCHAR));
					RegSetValueEx(reg_key, L"TMP", 0, REG_EXPAND_SZ, (void*)&path, (wcslen(path) + 1) * sizeof(WCHAR));
					RegCloseKey(reg_key);
					RegOpenKeyEx(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment", 0, KEY_SET_VALUE, &reg_key);
					GetDlgItemText(hDlg, ID_EDIT2, path, _countof(path));
					RegSetValueEx(reg_key, L"TEMP", 0, REG_EXPAND_SZ, (void*)&path, (wcslen(path) + 1) * sizeof(WCHAR));
					RegSetValueEx(reg_key, L"TMP", 0, REG_EXPAND_SZ, (void*)&path, (wcslen(path) + 1) * sizeof(WCHAR));
					RegCloseKey(reg_key);
				} else {
					GetDlgItemText(hDlg, ID_EDIT4, path, _countof(path));
					CreateDirectory(path, NULL);
					h = CreateFile(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
					GetDlgItemText(hDlg, ID_EDIT5, path, _countof(path));
					RtlDosPathNameToNtPathName_U(path, &nt_path, NULL, NULL);
					i = wcslen(path) << 1;
					ZeroMemory(&reparse_buf, sizeof reparse_buf);
					reparse_buf.rdb.ReparseTag = IO_REPARSE_TAG_MOUNT_POINT;
					reparse_buf.rdb.ReparseDataLength = sizeof(reparse_buf.rdb.MountPointReparseBuffer) + nt_path.Length + i + 2;
					reparse_buf.rdb.MountPointReparseBuffer.SubstituteNameLength = nt_path.Length;
					reparse_buf.rdb.MountPointReparseBuffer.PrintNameOffset = nt_path.Length + 2;
					reparse_buf.rdb.MountPointReparseBuffer.PrintNameLength = i;
					memcpy(reparse_buf.rdb.MountPointReparseBuffer.PathBuffer, nt_path.Buffer, nt_path.Length);
					memcpy(reparse_buf.rdb.MountPointReparseBuffer.PathBuffer + (nt_path.Length >> 1) + 1, path, i);
					if (DeviceIoControl(h, FSCTL_SET_REPARSE_POINT, &reparse_buf, 20 + nt_path.Length + i, NULL, 0, &data_size, NULL)) {
						RegOpenKeyExA(HKEY_CURRENT_USER, "Environment", 0, KEY_SET_VALUE, &reg_key);
						GetDlgItemText(hDlg, ID_EDIT4, path, _countof(path));
						i = (wcslen(path) + 1) * sizeof(WCHAR);
						RegSetValueEx(reg_key, L"TEMP", 0, REG_EXPAND_SZ, (void*)&path, i);
						RegSetValueEx(reg_key, L"TMP", 0, REG_EXPAND_SZ, (void*)&path, i);
						RegCloseKey(reg_key);
						RegOpenKeyEx(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment", 0, KEY_SET_VALUE, &reg_key);
						RegSetValueEx(reg_key, L"TEMP", 0, REG_EXPAND_SZ, (void*)&path, i);
						RegSetValueEx(reg_key, L"TMP", 0, REG_EXPAND_SZ, (void*)&path, i);
						RegCloseKey(reg_key);
					} else {
						FormatMessage(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, GetLastError(), 0, (LPTSTR)&error_msg, 0, NULL);
						_snwprintf(reparse_buf.path, _countof(reparse_buf.path) - 1, L"%s\n%s", t[TEMP_11] ? t[TEMP_11] : L"Error: cannot create junction.", error_msg);
						reparse_buf.path[_countof(reparse_buf.path) - 1] = 0;
						MessageBox(hDlg, reparse_buf.path, L"AIM Toolkit", MB_ICONERROR);
						LocalFree(error_msg);
					}
					CloseHandle(h);
					LocalFree(nt_path.Buffer);
				}

				EndDialog(hDlg, 0);
			}

			if (LOWORD(wParam) == IDCANCEL)
				EndDialog(hDlg, 0);

			return TRUE;

		case WM_ENDSESSION:
			configure_services_and_exit();

		default:
			return FALSE;
	}
}

static INT_PTR __stdcall DynProc(HWND hDlg, UINT Msg, WPARAM wParam, LPARAM lParam)
{
	TOOLINFO ti;
	int i;

	switch (Msg)
	{
		case WM_INITDIALOG:
			SendMessage(hDlg, WM_SETICON, ICON_SMALL, (LPARAM)hIcon);

			// set localized strings
			if (t[0]) {
				SetDlgItemText(hDlg, ID_TEXT6, t[DYN_1]);
				SetDlgItemText(hDlg, ID_TITLE, t[DYN_5]);
				SetDlgItemText(hDlg, ID_TEXT7, t[DYN_6]);
				SetDlgItemText(hDlg, ID_TEXT1, t[DYN_7]);
				SetDlgItemText(hDlg, ID_TEXT2, t[DYN_8]);
				SetDlgItemText(hDlg, ID_TEXT3, t[DYN_9]);
				SetDlgItemText(hDlg, ID_TEXT4, t[DYN_10]);
				SetDlgItemText(hDlg, ID_TEXT5, t[DYN_11]);
				SetDlgItemText(hDlg, ID_TEXT8, t[DYN_12]);
				SetDlgItemText(hDlg, IDOK, t[DYN_13]);
				SetDlgItemText(hDlg, IDCANCEL, t[DYN_14]);
			}

			// add tooltips
			ttip_on_disabled_ctrl = FALSE;
			ti.hwnd = hDlg;
			ti.uId = ID_COMBO5;
			hwnd_combo5 = add_tooltip(&ti);
			ti.uId = ID_EDIT11;
			hwnd_edit11 = add_tooltip(&ti);
			ti.uId = ID_EDIT12;
			hwnd_edit12 = add_tooltip(&ti);
			ti.uId = ID_EDIT13;
			hwnd_edit13 = add_tooltip(&ti);
			ti.uId = ID_EDIT14;
			hwnd_edit14 = add_tooltip(&ti);

			// initialize controls
			for (i = DYN_2; i <= DYN_4; i++)
				SendMessage(hwnd_combo5, CB_ADDSTRING, 0, (LPARAM)t[i]);
			SendMessage(hwnd_combo5, CB_SETCURSEL, dyn_method, 0);
			SetDlgItemInt(hDlg, ID_EDIT11, block_size, FALSE);
			SetDlgItemInt(hDlg, ID_EDIT12, clean_ratio, FALSE);
			SetDlgItemInt(hDlg, ID_EDIT13, clean_timer, FALSE);
			SetDlgItemInt(hDlg, ID_EDIT14, max_activity, FALSE);

			return TRUE;

		case WM_NOTIFY:
			if (((NMHDR*)lParam)->code == TTN_GETDISPINFO) {
				if (((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_combo5)
					((NMTTDISPINFO*)lParam)->lpszText = t[DYNTT_1];
				if (((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_edit11)
					((NMTTDISPINFO*)lParam)->lpszText = t[DYNTT_2];
				if (((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_edit12)
					((NMTTDISPINFO*)lParam)->lpszText = t[DYNTT_3];
				if (((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_edit13)
					((NMTTDISPINFO*)lParam)->lpszText = t[DYNTT_4];
				if (((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_edit14)
					((NMTTDISPINFO*)lParam)->lpszText = t[DYNTT_5];
			}
			return TRUE;

		case WM_COMMAND:
			switch (LOWORD(wParam))
			{
				case IDOK:
					dyn_method = SendMessage(hwnd_combo5, CB_GETCURSEL, 0, 0);
					clean_ratio = GetDlgItemInt(hDlg, ID_EDIT12, NULL, FALSE);
					clean_timer = GetDlgItemInt(hDlg, ID_EDIT13, NULL, FALSE);
					max_activity = GetDlgItemInt(hDlg, ID_EDIT14, NULL, FALSE);
					block_size = GetDlgItemInt(hDlg, ID_EDIT11, NULL, FALSE);
					if (block_size < 12) block_size = 12;
					if (block_size > 30) block_size = 30;

				case IDCANCEL:
					ti.cbSize = sizeof(TOOLINFO);
					ti.hwnd = hDlg;
					ti.uId = (UINT_PTR)hwnd_edit14;
					SendMessage(hTTip, TTM_DELTOOL, 0, (LPARAM)&ti);
					ti.uId = (UINT_PTR)hwnd_edit13;
					SendMessage(hTTip, TTM_DELTOOL, 0, (LPARAM)&ti);
					ti.uId = (UINT_PTR)hwnd_edit12;
					SendMessage(hTTip, TTM_DELTOOL, 0, (LPARAM)&ti);
					ti.uId = (UINT_PTR)hwnd_edit11;
					SendMessage(hTTip, TTM_DELTOOL, 0, (LPARAM)&ti);
					ti.uId = (UINT_PTR)hwnd_combo5;
					SendMessage(hTTip, TTM_DELTOOL, 0, (LPARAM)&ti);
					EndDialog(hDlg, 0);
			}
			return TRUE;

		case WM_ENDSESSION:
			configure_services_and_exit();

		default:
			return FALSE;
	}
}

static INT_PTR __stdcall WarnProc(HWND hDlg, UINT Msg, WPARAM wParam, LPARAM lParam)
{
	PAINTSTRUCT paint;
	DWORD flags;
	WCHAR cmd_line[] = L"control /name Microsoft.PowerOptions /page pageGlobalSettings";

	switch (Msg)
	{
		case WM_INITDIALOG:
			SendMessage(hDlg, WM_SETICON, ICON_SMALL, (LPARAM)hIcon);

			// set localized strings
			if (t[0]) {
				SetDlgItemText(hDlg, ID_TEXT1, t[WARN_1]);
				SetDlgItemText(hDlg, ID_PBUTTON1, t[WARN_2]);
				SetDlgItemText(hDlg, ID_CHECK1, t[WARN_3]);
				SetDlgItemText(hDlg, ID_PBUTTON2, t[WARN_4]);
			}

			icon_coord.left = 14;
			icon_coord.top = 18;
			MapDialogRect(hDlg, &icon_coord);
			SetFocus(GetDlgItem(hDlg, ID_PBUTTON2));
			MessageBeep(MB_ICONWARNING);
			return FALSE;

		case WM_PAINT:
			DrawIcon(BeginPaint(hDlg, &paint), icon_coord.left, icon_coord.top, hIcon_warn);
			EndPaint(hDlg, &paint);
			return TRUE;

		case WM_COMMAND:
			switch (LOWORD(wParam))
			{
				case ID_PBUTTON1:
					start_process(cmd_line, FALSE);

				case ID_PBUTTON2:
					if (IsDlgButtonChecked(hDlg, ID_CHECK1)) {
						flags = 0;
						reg_query_dword(L"DlgFlags", &flags);
						flags |= FLAG_FASTSTARTUP;
						reg_set_dword(L"DlgFlags", &flags);
					}

				case IDCANCEL:
					EndDialog(hDlg, 0);
			}
			return TRUE;

		case WM_ENDSESSION:
			configure_services_and_exit();

		default:
			return FALSE;
	}
}

static DWORD __stdcall ApplyParameters(LPVOID lpParam)
{
	SHELLEXECUTEINFO ShExInf = {sizeof ShExInf};
	HANDLE h, h_ffv, h_vol;
	DWORD dw, attrib, n_device, n_disk = -1, flags, s;
	WCHAR cmd_line[2 * MAX_PATH + 200];
	WCHAR label_tmp[34];
	WCHAR vol[50], path_vol[MAX_PATH + 8];
	WCHAR param_name[64];
	UINT size_kb;
	WCHAR *current_MP;
	WCHAR *svc_arg[2];
	ULONGLONG size_byte;
	DRIVE_LAYOUT_INFORMATION drv_layout = {1};
	BOOL profile_copy_ok = TRUE;
	VOLUME_DISK_EXTENTS disk_extent;
	SET_DISK_ATTRIBUTES disk_attrib = {sizeof(SET_DISK_ATTRIBUTES)};
	int i;

	notif(RGB(255, 255, 0), t[MSG_1]);

	// check size parameter
	size_kb = min(drive_size, UINT_MAX >> (unit * 10)) << (unit * 10);
	if (!mount_file) {
		if (size_kb < min_size[fsys.filesystem][cluster]) {
			_snwprintf(cmd_line, _countof(cmd_line), t[MSG_2], min_size[fsys.filesystem][cluster]);
size_error:
			MessageBox(hwnd[0], cmd_line, L"AIM Toolkit", MB_ICONERROR);
			notif(RGB(255, 0, 0), t[MSG_4]);
			apply_ok = TRUE;
			return 0;
		}
		if ((fsys.filesystem == 1 || fsys.filesystem == 2) && size_kb > max_size[fsys.filesystem - 1][cluster]) {
			_snwprintf(cmd_line, _countof(cmd_line), t[MSG_3], max_size[fsys.filesystem - 1][cluster] >> (unit * 10), unit_list[unit]);
			goto size_error;
		}
	}

	if (is_faststartup_enabled())
		DialogBox(hinst, L"WARN_DLG", hwnd[0], WarnProc);

	// check the folder of mount point or the drive letter and unmount it
	if (use_mount_point) {
		attrib = GetFileAttributes(mount_point);
		if (attrib == INVALID_FILE_ATTRIBUTES || ((attrib & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == FILE_ATTRIBUTE_DIRECTORY && !PathIsDirectoryEmpty(mount_point))) {
			MessageBox(hwnd[0], t[MSG_5], L"AIM Toolkit", MB_ICONERROR);
			notif(RGB(255, 0, 0), t[MSG_5]);
			apply_ok = TRUE;
			return 0;
		}
		if (is_AIM_device(mount_point) && MessageBox(hwnd[0], t[MSG_6], L"AIM Toolkit", MB_OKCANCEL | MB_ICONWARNING) != IDOK) {
			notif(RGB(0, 255, 0), t[MSG_0]);
			apply_ok = TRUE;
			return 0;
		}
		notif(RGB(255, 255, 0), t[MSG_7]);
		remove_mount_point();
	} else {
		if (is_AIM_device(drive_select)) {
			if (MessageBox(hwnd[0], t[MSG_8], L"AIM Toolkit", MB_OKCANCEL | MB_ICONWARNING) != IDOK) {
				notif(RGB(0, 255, 0), t[MSG_0]);
				apply_ok = TRUE;
				return 0;
			} else {
				notif(RGB(255, 255, 0), t[MSG_9]);
				_snwprintf(cmd_line, _countof(cmd_line), L"aim_ll -D -m %s", drive_select);
				start_process(cmd_line, TRUE);
			}
		}
	}

	// check if the drive is now free
	if (!use_mount_point)
		for (i = 0;; i++) {
			if (i == 40) {
				MessageBox(hwnd[0], t[MSG_10], L"AIM Toolkit", MB_ICONERROR);
				notif(RGB(255, 0, 0), t[MSG_10]);
				apply_ok = TRUE;
				return 0;
			}
			if (GetLogicalDrives() & 1 << (drive_select[0] - 'A'))
				Sleep(100);
			else break;
		}

	current_MP = use_mount_point ? mount_point : drive_select;

	// build the ramdisk
	notif(RGB(255, 255, 0), t[MSG_11]);
	wcscpy(label_tmp, label);
	if (fsys.filesystem) label_tmp[11] = 0;
	if (dynamic) {
		if (mount_file) i = _snwprintf(cmd_line, MAX_PATH + 4, L"\"%s\" ", image_file);
		else i = _snwprintf(cmd_line, 22, L"%llu ", (ULONGLONG)drive_size << (unit * 10));
		if (dyn_method == 1 || (!dyn_method && !fsys.filesystem && is_trim_enabled())) i += _snwprintf(&cmd_line[i], 4, L"-1 ");
		else i += _snwprintf(&cmd_line[i], 34, L"%u %u %u ", clean_ratio, clean_timer, max_activity);
		_snwprintf(&cmd_line[i], 320, L"%u %u \"/fs:%s %S%S\" \"%s\" %u %u %ld", awealloc, block_size, filesystem_list[fsys.filesystem], compress_list[fsys.l == 0x100], cluster_list[cluster], label_tmp, sector_size, rem, (LONG)numa_node);
		svc_arg[0] = current_MP;
		svc_arg[1] = cmd_line;
		h = CreateEventA(NULL, FALSE, FALSE, "Global\\RamDynSvcEvent");
		StartService(h_svc, 2, (void*)svc_arg);
		WaitForSingleObject(h, 3600000);
		CloseHandle(h);
		_snwprintf(path_vol, MAX_PATH + 1, L"%s\\", current_MP);
	} else {
		for (i = 0; i < 20; i++) {
			n_device = IMSCSI_AUTO_DEVICE_NUMBER;
			size_byte = dynamic || mount_file ? 0 : ((ULONGLONG)drive_size << ((unit + 1) * 10)) + MBR_SPACE;
			s = sector_size;
			flags = awealloc ? IMSCSI_DEVICE_TYPE_HD | IMSCSI_TYPE_FILE | IMSCSI_FILE_TYPE_AWEALLOC : IMSCSI_DEVICE_TYPE_HD | IMSCSI_TYPE_VM;
			if (rem) flags |= IMSCSI_OPTION_REMOVABLE;
			if (ImScsiCreateDevice(NULL, INVALID_HANDLE_VALUE, (DEVICE_NUMBER*)&n_device, (LARGE_INTEGER*)&size_byte, &s, NULL, &flags, mount_file ? image_file : NULL, FALSE, NULL, FALSE)) goto create_ok;
			Sleep(500);
		}
		MessageBox(hwnd[0], t[MSG_12], L"AIM Toolkit", MB_ICONERROR);
		notif(RGB(255, 0, 0), t[MSG_12]);
		apply_ok = TRUE;
		return 0;
create_ok:
		while ((h = (HANDLE)ImScsiOpenDiskByDeviceNumber((DEVICE_NUMBER)n_device, IMSCSI_ANY_PORT_NUMBER, &n_disk)) == INVALID_HANDLE_VALUE) {
			Sleep(200); ImScsiRescanScsiAdapter();
		}
		disk_attrib.AttributesMask = DISK_ATTRIBUTE_OFFLINE | DISK_ATTRIBUTE_READ_ONLY;
		DeviceIoControl(h, IOCTL_DISK_SET_DISK_ATTRIBUTES, &disk_attrib, sizeof disk_attrib, NULL, 0, &dw, NULL);
		if (!mount_file) {
			drv_layout.Signature = crc32(current_MP, wcslen(current_MP) * sizeof(WCHAR));
			drv_layout.PartitionEntry[0].StartingOffset.QuadPart = MBR_SPACE;
			drv_layout.PartitionEntry[0].PartitionLength.QuadPart = size_byte - MBR_SPACE;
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
							if (GetVolumePathNamesForVolumeName(vol, path_vol, _countof(path_vol), &dw))
								DeleteVolumeMountPoint(path_vol);
							DeviceIoControl(h_vol, IOCTL_VOLUME_ONLINE, NULL, 0, NULL, 0, &dw, NULL);
							CloseHandle(h_vol);
							FindVolumeClose(h_ffv);
							goto format;
						}
						CloseHandle(h_vol);
					}
				} while (FindNextVolume(h_ffv, vol, _countof(vol)));
				FindVolumeClose(h_ffv);
			}
			Sleep(100);
			if (i % 80 == 79) ImScsiRescanScsiAdapter();
		}
		MessageBox(hwnd[0], t[MSG_13], L"AIM Toolkit", MB_ICONERROR);
		notif(RGB(255, 0, 0), t[MSG_13]);
		apply_ok = TRUE;
		return 0;
format:
		if (!mount_file && !GetVolumeInformation(vol, NULL, 0, NULL, NULL, NULL, NULL, 0)) {
			vol[48] = 0;
			_snwprintf(cmd_line, _countof(cmd_line), L"format.com %s /fs:%s %S%S%S /y", vol, filesystem_list[fsys.filesystem], compress_list[fsys.l == 0x100], quickf_list[quick_format], cluster_list[cluster]);
			start_process(cmd_line, TRUE);
		}
		vol[48] = '\\';
		_snwprintf(path_vol, MAX_PATH + 1, L"%s\\", current_MP);
		SetVolumeMountPoint(path_vol, vol);
		SetVolumeLabel(vol, label_tmp);
	}

	// check whether the drive is mounted and contains a valid file system
	EnableWindow(hwnd_pbutton3, is_AIM_device(drive_select));
	for (i = 0;; i++) {
		if (GetVolumeInformation(path_vol, NULL, 0, &volume_id, NULL, NULL, NULL, 0)) break;
		if (i < 100) {
			Sleep(100);
			continue;
		}
		if (GetLastError() == ERROR_UNRECOGNIZED_VOLUME) {
			MessageBox(hwnd[0], mount_file ? t[MSG_14] : t[MSG_15], L"AIM Toolkit", MB_ICONERROR);
			notif(RGB(255, 0, 0), mount_file ? t[MSG_14] : t[MSG_15]);
		} else {
			MessageBox(hwnd[0], t[MSG_16], L"AIM Toolkit", MB_ICONERROR);
			notif(RGB(255, 0, 0), t[MSG_16]);
		}
		apply_ok = TRUE;
		return 0;
	}

	/* Create the optional standard TEMP and application-cache tree on a
	   freshly formatted, memory-backed RAM disk. */
	if (!mount_file && temp_folder && !create_ramdisk_standard_folders(path_vol, auto_folders)) {
		DWORD error = GetLastError();
		_snwprintf(cmd_line, _countof(cmd_line) - 1,
			L"Could not create the standard RAM-disk folders (Windows error %lu).", error);
		cmd_line[_countof(cmd_line) - 1] = 0;
		MessageBox(hwnd[0], cmd_line, L"AIM Toolkit", MB_ICONERROR);
		notif(RGB(255, 0, 0), cmd_line);
		apply_ok = TRUE;
		return 0;
	}

	// copy files
	if (mount_dir) {
		notif(RGB(255, 255, 0), t[MSG_17]);
		PathAddBackslash(image_file);
		_snwprintf(cmd_line, _countof(cmd_line), L"xcopy \"%s*\" \"%s\" /e /c /q /h /k /y /b", image_file, current_MP);
		if (!fsys.filesystem) wcscat(cmd_line, L" /x");
		if (start_process(cmd_line, TRUE))
			MessageBox(hwnd[0], t[MSG_18], L"AIM Toolkit", MB_ICONERROR);
		else
			sync_flags |= 8;
		if ((sync_flags & 3) == 3 && image_file[0]) {
			_snwprintf(cmd_line, _countof(cmd_line), L"attrib -a \"%s\\*\" /s /l", current_MP);
			start_process(cmd_line, TRUE);
		}
	}
	if (mount_file) sync_flags |= 8;

	// run user command
	if (run_object[0]) {
		notif(RGB(255, 255, 0), t[MSG_19]);
		svc_arg[0] = run_object;
		for (i = 0;; i++) {
			if (StartService(h_svc, 1, (void*)svc_arg)) break;
			if (i == 39 || GetLastError() != ERROR_SERVICE_ALREADY_RUNNING) {
				MessageBox(hwnd[0], t[MSG_20], L"AIM Toolkit", MB_ICONERROR);
				break;
			}
			Sleep(100);
		}
	}

	// show the mounted drive
	if (!use_mount_point && show_explorer) {
		notif(RGB(255, 255, 0), t[MSG_21]);
		ShExInf.fMask = SEE_MASK_INVOKEIDLIST;
		ShExInf.lpVerb = L"properties";
		ShExInf.lpFile = drive_select;
		ShExInf.nShow = SW_SHOWNORMAL;
		ShellExecuteEx(&ShExInf);
	}

	// save parameters
	notif(RGB(255, 255, 0), t[MSG_22]);
	param_name[0] = wanted_drive;
	param_name[1] = '_';
	if (mount_current && !copy_list_param(param_name, FALSE)) profile_copy_ok = FALSE;
	if ((reg_sync_flags || sync_interval) && reg_image_file && !reg_use_MP &&
		!copy_list_param(param_name, TRUE)) profile_copy_ok = FALSE;

	wanted_drive = drive_select[0];
	reg_use_MP = use_mount_point;
	mount_current = win_boot & !use_mount_point;
	reg_sync_flags = sync_flags;
	PathRemoveBackslash(image_file);
	reg_image_file = image_file[0];
	reg_set_dword(L"DriveSize", &drive_size);
	reg_set_dword(L"Unit", &unit);
	reg_set_dword(L"Dynamic", &dynamic);
	reg_set_dword(L"WantedDrive", &wanted_drive);
	reg_set_dword(L"FileSystem", (DWORD*)&fsys);
	reg_set_dword(L"WinBoot", &win_boot);
	reg_set_dword(L"TempFolder", &temp_folder);
    RegSetValueExW(registry_key, L"AutoFolders", 0, REG_SZ, (const BYTE*)auto_folders, (DWORD)((wcslen(auto_folders)+1)*sizeof(WCHAR)));
	reg_set_dword(L"Cluster", &cluster);
	RegSetValueEx(registry_key, L"Label", 0, REG_SZ, (void*)&label, (wcslen(label) + 1) * sizeof(WCHAR));
	reg_set_dword(L"QuickFormat", &quick_format);
	reg_set_dword(L"Awealloc", &awealloc);
	reg_set_dword(L"Removable", &rem);
	reg_set_dword(L"SectorSize", &sector_size);
	reg_set_dword(L"DynMethod", &dyn_method);
	reg_set_dword(L"CleanRatio", &clean_ratio);
	reg_set_dword(L"CleanTimer", &clean_timer);
	reg_set_dword(L"MaxActivity", &max_activity);
	reg_set_dword(L"BlockSize", &block_size);
	reg_set_dword(L"NumaNode", &numa_node);
	reg_set_dword(L"RDUseMP", &use_mount_point);
	RegSetValueEx(registry_key, L"RDMountPoint", 0, REG_SZ, (void*)&mount_point, (wcslen(mount_point) + 1) * sizeof(WCHAR));
	RegSetValueEx(registry_key, L"RunObject", 0, REG_SZ, (void*)&run_object, (wcslen(run_object) + 1) * sizeof(WCHAR));
	RegSetValueEx(registry_key, L"ImageFile", 0, REG_SZ, (void*)&image_file, (wcslen(image_file) + 1) * sizeof(WCHAR));
 	reg_set_dword(L"SyncFlags", &sync_flags);
	reg_set_dword(L"SyncInterval", &sync_interval);
	RegSetValueEx(registry_key, L"SyncExcluded", 0, REG_SZ, (void*)&sync_excluded, (wcslen(sync_excluded) + 1) * sizeof(WCHAR));
	reg_set_dword(L"VolumeID", &volume_id);
	reg_set_dword(L"RDMountCurrent", &mount_current);

	if (!use_mount_point)
		// remove previous parameters in case of redefining of an existing ramdisk
		remove_reg_param(drive_select[0]);
	else {
		param_name[1] = '_';
		wcscpy(&param_name[2], L"RDMountPoint");
		for (param_name[0] = '0'; param_name[0] <= '9'; param_name[0]++)
			if (reg_query_dword(param_name, &dw) == ERROR_FILE_NOT_FOUND) break;
		if (param_name[0] > '9' && (win_boot || ((sync_flags & 0x11 || sync_interval) && image_file[0])))
			MessageBox(hwnd[0], t[MSG_23], L"AIM Toolkit", MB_ICONWARNING);
		else {
			if (win_boot && !copy_list_param(param_name, FALSE)) profile_copy_ok = FALSE;
			if ((sync_flags || sync_interval) && image_file[0] &&
				!copy_list_param(param_name, TRUE)) profile_copy_ok = FALSE;
		}
		load_mount_point();
	}

	if (profile_copy_ok)
		notif(RGB(0, 255, 0), t[MSG_25]);
	else {
		notif(RGB(255, 0, 0), L"Profile configuration could not be saved completely.");
		MessageBox(hwnd[0], L"One or more RAM-disk profile settings could not be copied. Automatic startup or synchronization settings may be incomplete.", L"AIM Toolkit", MB_ICONERROR);
	}

	apply_ok = TRUE;
	return 0;
}

static INT_PTR __stdcall AutoFoldersProc(HWND hDlg, UINT Msg, WPARAM wParam, LPARAM lParam)
{
    if (Msg == WM_INITDIALOG) {
        SendDlgItemMessageW(hDlg, ID_EDIT7, EM_LIMITTEXT,
            AIMTK_AUTO_FOLDER_LIST_MAX_CHARS - 1, 0);
        SetDlgItemTextW(hDlg, ID_EDIT7, auto_folders);
        return TRUE;
    }
    if (Msg == WM_COMMAND && LOWORD(wParam) == IDOK) {
        DWORD bad_line = 0;
        WCHAR candidate[AIMTK_AUTO_FOLDER_LIST_MAX_CHARS];
        GetDlgItemTextW(hDlg, ID_EDIT7, candidate, _countof(candidate));
        if (!AIMTKValidateAutoFolderList(candidate,
                AIMTK_AUTO_FOLDER_LIST_MAX_CHARS, &bad_line)) {
            WCHAR message[160];
            if (bad_line)
                _snwprintf(message, _countof(message)-1,
                    L"Invalid relative folder path on line %lu. Use paths inside the RAM disk only.", bad_line);
            else
                lstrcpyW(message, L"Folder list exceeds the supported length or contains invalid text.");
            message[_countof(message)-1] = 0;
            MessageBoxW(hDlg, message, L"AIM Toolkit", MB_ICONERROR);
            return TRUE;
        }
        wcscpy(auto_folders, candidate);
        EndDialog(hDlg, IDOK);
        return TRUE;
    }
    if (Msg == WM_COMMAND && LOWORD(wParam) == IDCANCEL) {
        EndDialog(hDlg, IDCANCEL);
        return TRUE;
    }
    return FALSE;
}

static INT_PTR __stdcall Tab1Proc(HWND hDlg, UINT Msg, WPARAM wParam, LPARAM lParam)
{
	DWORD mask;
	WCHAR d[4];
	BOOL Translated;
	TOOLINFO ti;
	int n_drive, i;

	switch (Msg)
	{
		case WM_INITDIALOG:
			hwnd[1] = hDlg;
			hwnd[0] = GetParent(hDlg);

			// add tooltips
			ttip_on_disabled_ctrl = TRUE;
			ti.hwnd = hDlg;
			ti.uId = ID_EDIT1;
			hwnd_edit1 = add_tooltip(&ti);
			ti.uId = ID_CHECK1;
			hwnd_check1 = add_tooltip(&ti);
			ti.uId = ID_COMBO2;
			hwnd_combo2 = add_tooltip(&ti);
			ti.uId = ID_PBUTTON3;
			hwnd_pbutton3 = add_tooltip(&ti);
			ti.uId = ID_CHECK2;
			hwnd_check2 = add_tooltip(&ti);
			ti.uId = ID_CHECK3;
			hwnd_check3 = add_tooltip(&ti);

			// set localized strings
			if (t[0]) {
				SetDlgItemText(hwnd[0], IDOK, t[PS_OK]);
				SetDlgItemText(hwnd[0], IDCANCEL, t[PS_EXIT]);

				SetDlgItemText(hDlg, ID_TITLE, t[TITLE]);
				SetDlgItemText(hDlg, ID_TEXT3, t[TAB1_1]);
				SetDlgItemText(hDlg, ID_RB1, t[TAB1_2]);
				SetDlgItemText(hDlg, ID_RB2, t[TAB1_3]);
				SetDlgItemText(hDlg, ID_RB3, t[TAB1_4]);
				SetDlgItemText(hDlg, ID_CHECK1, t[TAB1_5]);
				SetDlgItemText(hDlg, ID_TEXT4, t[TAB1_6]);
				SetDlgItemText(hDlg, ID_PBUTTON3, t[TAB1_7]);
				SetDlgItemText(hDlg, ID_TEXT5, t[TAB1_8]);
				SetDlgItemText(hDlg, ID_CHECK2, t[TAB1_9]);
				SetDlgItemText(hDlg, ID_CHECK3, t[TAB1_10]);
				SetDlgItemText(hDlg, ID_CHECK3, L"Create startup folders");
                SetDlgItemText(hDlg, ID_PBUTTON6, L"Configure folders...");
				SetDlgItemText(hDlg, ID_PBUTTON4, t[TAB1_11]);
				SetDlgItemText(hDlg, ID_TEXT1, t[MSG_0]);
			}

			// initialize controls
			SetDlgItemInt(hDlg, ID_EDIT1, drive_size, FALSE);
			CheckRadioButton(hDlg, ID_RB1, ID_RB3, ID_RB1 + unit);
			CheckDlgButton(hDlg, ID_CHECK1, dynamic);
			CheckDlgButton(hDlg, ID_CHECK2, win_boot);
			CheckDlgButton(hDlg, ID_CHECK3, temp_folder);

			// set list of available drives
			drive_default = n_drive = 0;
			mask = mask0 | GetLogicalDrives();
			d[1] = ':'; d[2] = 0;
			for (d[0] = 'A'; d[0] <= 'Z'; d[0]++) {
				if (!(mask & 1) || is_AIM_device(d)) {
					if (d[0] == wanted_drive) drive_default = n_drive;
					drive_list[n_drive][0] = d[0];
					drive_list[n_drive][1] = ':';
					SendDlgItemMessage(hDlg, ID_COMBO1, CB_ADDSTRING, 0, (LPARAM)drive_list[n_drive++]);
				}
				mask >>= 1;
			}
			SendDlgItemMessage(hDlg, ID_COMBO1, CB_SETCURSEL, drive_default, 0);

			for (i = 0; i < _countof(filesystem_list); i++)
				SendMessage(hwnd_combo2, CB_ADDSTRING, 0, (LPARAM)filesystem_list[i]);
			SendMessage(hwnd_combo2, CB_SETCURSEL, fsys.filesystem, 0);

			item_enable = !mount_file;

			// set notification circle
			MapDialogRect(hDlg, &circle);
			color = RGB(0, 255, 0);

			init1_ok = TRUE;
			return TRUE;

		case WM_PAINT:
			circ_draw(hDlg);
			return TRUE;

		case WM_NOTIFY:
			if (((NMHDR*)lParam)->code == TTN_GETDISPINFO) {
				if (((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_edit1 || ((NMHDR*)lParam)->idFrom == ID_EDIT1) {
					_snwprintf(TTip_txt, 99, t[TTIP1_1], (min_size[fsys.filesystem][cluster] + (1 << (unit * 10)) - 1) >> (unit * 10), t[TAB1_2 + unit]);
					TTip_txt[99] = 0;
					if (fsys.filesystem == 1 || fsys.filesystem == 2) {
						TTip_txt[i = wcslen(TTip_txt)] = '\n';
						_snwprintf(&TTip_txt[i + 1], 99, t[TTIP1_2], max_size[fsys.filesystem - 1][cluster] >> (unit * 10), t[TAB1_2 + unit]);
					}
					((NMTTDISPINFO*)lParam)->lpszText = TTip_txt;
				}
				if (((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_check1)
					((NMTTDISPINFO*)lParam)->lpszText = t[TTIP1_3];
				if (((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_pbutton3 || ((NMHDR*)lParam)->idFrom == ID_PBUTTON3)
					((NMTTDISPINFO*)lParam)->lpszText = t[TTIP1_4];
				if (((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_combo2 || ((NMHDR*)lParam)->idFrom == ID_COMBO2)
					((NMTTDISPINFO*)lParam)->lpszText = t[TTIP1_5];
				if (((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_check2)
					((NMTTDISPINFO*)lParam)->lpszText = t[TTIP1_6];
				if (((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_check3 || ((NMHDR*)lParam)->idFrom == ID_CHECK3)
					((NMTTDISPINFO*)lParam)->lpszText = L"Creates each configured relative path after formatting a memory-backed RAM disk. Image files are not affected.";
			}

			if (((NMHDR*)lParam)->code == PSN_APPLY) {
				SetWindowLongPtr(hDlg, DWLP_MSGRESULT, use_mount_point ? PSNRET_INVALID_NOCHANGEPAGE : PSNRET_INVALID); // prevent PropertySheet to be closed with the OK button
				if (apply_ok) {
					apply_ok = FALSE;
					CreateThread(NULL, 0, ApplyParameters, NULL, 0, NULL);
				}
			}

			if (((NMHDR*)lParam)->code != PSN_SETACTIVE) return TRUE;
			wParam = 0;

		case WM_COMMAND:
			if (!init1_ok) return FALSE;

			// update parameters
			drive_size = GetDlgItemInt(hDlg, ID_EDIT1, &Translated, FALSE);
			if (!Translated) drive_size = UINT_MAX;
			for (i = 0; i < 3; i++)
				if (IsDlgButtonChecked(hDlg, ID_RB1 + i)) unit = i;
			dynamic = IsDlgButtonChecked(hDlg, ID_CHECK1);
			if (!dynamic && awealloc == 2) {
				awealloc = 0;
				CheckRadioButton(hwnd[2], ID_RB1, ID_RB3, ID_RB1);
			}
			wcscpy(drive_select, drive_list[SendDlgItemMessage(hDlg, ID_COMBO1, CB_GETCURSEL, 0, 0)]);
			fsys.filesystem = SendMessage(hwnd_combo2, CB_GETCURSEL, 0, 0);
			win_boot = IsDlgButtonChecked(hDlg, ID_CHECK2);
			temp_folder = IsDlgButtonChecked(hDlg, ID_CHECK3);

			// manage controls activation
			EnableWindow(GetDlgItem(hDlg, ID_TEXT3), item_enable);
			EnableWindow(hwnd_edit1, item_enable);
			EnableWindow(GetDlgItem(hDlg, ID_RB1), item_enable);
			EnableWindow(GetDlgItem(hDlg, ID_RB2), item_enable);
			EnableWindow(GetDlgItem(hDlg, ID_RB3), item_enable);
			EnableWindow(GetDlgItem(hDlg, ID_TEXT5), item_enable);
			EnableWindow(hwnd_combo2, item_enable);
			EnableWindow(GetDlgItem(hDlg, ID_CHECK3), item_enable);
			EnableWindow(hwnd_pbutton3, is_AIM_device(drive_select));

			if (LOWORD(wParam) == ID_CHECK1 && SeLockMemoryPrivilege_required())
				CheckDlgButton(hDlg, ID_CHECK1, dynamic = FALSE);

			if (LOWORD(wParam) == ID_PBUTTON3) {
				init1_ok = apply_ok = FALSE;
				CreateThread(NULL, 0, UnmountDrive, NULL, 0, NULL);
			}

			if (LOWORD(wParam) == ID_PBUTTON4)
				DialogBox(hinst, L"VAR_DLG", hwnd[0], VarProc);
            if (LOWORD(wParam) == ID_PBUTTON6)
                DialogBox(hinst, L"AUTO_FOLDERS_DLG", hDlg, AutoFoldersProc);

			return TRUE;

		case WM_ENDSESSION:
			configure_services_and_exit();

		default:
			return FALSE;
	}
}

static INT_PTR __stdcall Tab2Proc(HWND hDlg, UINT Msg, WPARAM wParam, LPARAM lParam)
{
	OPENFILENAME ofn = {sizeof ofn};
	BROWSEINFO bi;
	LPITEMIDLIST pid_folder; // PIDLIST_ABSOLUTE on MSDN
	WCHAR text[4 * MAX_PATH + 100], temp_str[MAX_PATH + 6];
	TOOLINFO ti;
	_Bool sector_size_enabled;
	int i;

	switch (Msg)
	{
		case WM_INITDIALOG:
			hwnd[2] = hDlg;

			// add tooltips
			ttip_on_disabled_ctrl = TRUE;
			ti.hwnd = hDlg;
			ti.uId = ID_COMBO3;
			hwnd_combo3 = add_tooltip(&ti);
			ti.uId = ID_EDIT2;
			hwnd_edit2 = add_tooltip(&ti);
			ti.uId = ID_CHECK4;
			hwnd_check4 = add_tooltip(&ti);
			ti.uId = ID_CHECK5;
			hwnd_check5 = add_tooltip(&ti);
			ti.uId = ID_CHECK11;
			hwnd_check11 = add_tooltip(&ti);
			ti.uId = ID_RB1;
			hwnd_rb1 = add_tooltip(&ti);
			ti.uId = ID_RB2;
			hwnd_rb2 = add_tooltip(&ti);
			ti.uId = ID_RB3;
			hwnd_rb3 = add_tooltip(&ti);
			ti.uId = ID_CHECK7;
			hwnd_check7 = add_tooltip(&ti);
			ti.uId = ID_PBUTTON7;
			hwnd_pbutton7 = add_tooltip(&ti);

			combo4.cbSize = sizeof(COMBOBOXINFO);
			GetComboBoxInfo(GetDlgItem(hDlg, ID_COMBO4), &combo4);
			ti.uId = ID_COMBO4;
			add_tooltip(&ti);

			ti.uId = ID_EDIT6;
			hwnd_edit6 = add_tooltip(&ti);

			// set localized strings
			if (t[0]) {
				SetDlgItemText(hDlg, ID_TITLE, t[TITLE]);
				SetDlgItemText(hDlg, ID_TEXT6, t[TAB2_1]);
				SetDlgItemText(hDlg, ID_TEXT6, L"Allocation unit size:");
				SetDlgItemText(hDlg, ID_TEXT7, t[TAB2_2]);
				SetDlgItemText(hDlg, ID_CHECK4, t[TAB2_3]);
				SetDlgItemText(hDlg, ID_CHECK5, t[TAB2_4]);
				SetDlgItemText(hDlg, ID_CHECK11, t[TAB2_5]);
				SetDlgItemText(hDlg, ID_CHECK12, t[TAB2_6]);
				SetDlgItemText(hDlg, ID_PBUTTON9, t[TAB2_7]);
				SetDlgItemText(hDlg, ID_TEXT10, t[TAB2_8]);
				SetDlgItemText(hDlg, ID_RB1, t[TAB2_9]);
				SetDlgItemText(hDlg, ID_RB2, t[TAB2_10]);
				SetDlgItemText(hDlg, ID_RB3, t[TAB2_11]);
				SetDlgItemText(hDlg, ID_CHECK7, t[TAB2_12]);
				SetDlgItemText(hDlg, ID_PBUTTON7, t[TAB2_13]);
				SetDlgItemText(hDlg, ID_TEXT9, t[TAB2_14]);
				SetDlgItemText(hDlg, ID_TEXT1, t[MSG_0]);
				for (i = CLUST_0; i <= CLUST_8; i++)
					SendMessage(hwnd_combo3, CB_ADDSTRING, 0, (LPARAM)t[i]);
			} else {
				SendMessage(hwnd_combo3, CB_ADDSTRING, 0, (LPARAM)L"Default");
				SendMessage(hwnd_combo3, CB_ADDSTRING, 0, (LPARAM)L"0.5 KB");
				for (i = 1; i <= 64; i <<= 1) {
					_snwprintf(text, _countof(text), L"%d KB", i);
					SendMessage(hwnd_combo3, CB_ADDSTRING, 0, (LPARAM)text);
				}
			}

			// initialize controls
			SendMessage(hwnd_combo3, CB_SETCURSEL, cluster, 0);

			SetDlgItemText(hDlg, ID_EDIT2, label);

			CheckDlgButton(hDlg, ID_CHECK4, quick_format);
			CheckDlgButton(hDlg, ID_CHECK5, fsys.compress);
			CheckDlgButton(hDlg, ID_CHECK11, rem);
			CheckDlgButton(hDlg, ID_CHECK12, sector_size == 4096);
			CheckRadioButton(hDlg, ID_RB1, ID_RB3, ID_RB1 + awealloc);
			populate_numa_combo(hDlg);
			EnableWindow(hwnd_combo_numa, dynamic);

			CheckDlgButton(hDlg, ID_CHECK7, use_mount_point);
			SendMessage(combo4.hwndCombo, CB_LIMITTEXT, _countof(mount_point) - 1, 0);
			load_mount_point();

			SendMessage(hwnd_edit6, EM_SETLIMITTEXT, _countof(run_object) - 1, 0);
			SetDlgItemText(hDlg, ID_EDIT6, run_object);

			init2_ok = TRUE;
			return TRUE;

		case WM_PAINT:
			circ_draw(hDlg);
			return TRUE;

		case WM_NOTIFY:
			if (((NMHDR*)lParam)->code == TTN_GETDISPINFO) {
				if (((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_combo3 || ((NMHDR*)lParam)->idFrom == ID_COMBO3)
					((NMTTDISPINFO*)lParam)->lpszText = L"Allocation unit (cluster) size passed to format.com; Default lets Windows choose.";
				if (((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_edit2 || ((NMHDR*)lParam)->idFrom == ID_EDIT2)
					((NMTTDISPINFO*)lParam)->lpszText = t[TTIP2_2];
				if (((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_check4 || ((NMHDR*)lParam)->idFrom == ID_CHECK4)
					((NMTTDISPINFO*)lParam)->lpszText = L"Recommended for RAM disks: skips the full-volume scan and shortens formatting.";
				if (((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_check5 || ((NMHDR*)lParam)->idFrom == ID_CHECK5)
					((NMTTDISPINFO*)lParam)->lpszText = t[TTIP2_4];
				if (((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_check11)
					((NMTTDISPINFO*)lParam)->lpszText = t[TTIP2_5];
				if (((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_rb1 || ((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_rb2 || ((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_rb3 || ((NMHDR*)lParam)->idFrom == ID_RB3)
					((NMTTDISPINFO*)lParam)->lpszText = t[TTIP2_6];
				if (((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_check7)
					((NMTTDISPINFO*)lParam)->lpszText = t[TTIP2_7];
				if (((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_pbutton7 || ((NMHDR*)lParam)->idFrom == ID_PBUTTON7)
					((NMTTDISPINFO*)lParam)->lpszText = t[TTIP2_8];
				if (((NMHDR*)lParam)->idFrom == (UINT_PTR)combo4.hwndItem)
					((NMTTDISPINFO*)lParam)->lpszText = t[TTIP2_9];
				if (((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_edit6)
					((NMTTDISPINFO*)lParam)->lpszText = t[TTIP2_10];
			}
			if (((NMHDR*)lParam)->code != PSN_SETACTIVE) return TRUE;
			wParam = 0;

		case WM_COMMAND:
			if (!init2_ok) return FALSE;

			// update parameters
			cluster = SendMessage(hwnd_combo3, CB_GETCURSEL, 0, 0);
			SendMessage(hwnd_edit2, EM_SETLIMITTEXT, fsys.filesystem ? 11 : 32, 0);
			GetDlgItemText(hDlg, ID_EDIT2, label, 33);
			if (fsys.filesystem && wcslen(label) > 11) {
				label[11] = 0;
				SetDlgItemText(hDlg, ID_EDIT2, label);
			}
			quick_format = IsDlgButtonChecked(hDlg, ID_CHECK4);
			fsys.compress = IsDlgButtonChecked(hDlg, ID_CHECK5);
			rem = IsDlgButtonChecked(hDlg, ID_CHECK11);
			sector_size_enabled = !item_enable || !cluster || cluster >= 4;
			sector_size = IsDlgButtonChecked(hDlg, ID_CHECK12) && sector_size_enabled ? 4096 : 512;
			awealloc = IsDlgButtonChecked(hDlg, ID_RB2) + 2 * IsDlgButtonChecked(hDlg, ID_RB3);
			{
				LRESULT numa_selection = SendMessage(hwnd_combo_numa, CB_GETCURSEL, 0, 0);
				if (numa_selection != CB_ERR) {
					LRESULT node_data = SendMessage(hwnd_combo_numa, CB_GETITEMDATA, numa_selection, 0);
					if (node_data != CB_ERR) numa_node = (DWORD)node_data;
				}
			}
			use_mount_point = IsDlgButtonChecked(hDlg, ID_CHECK7);
			GetDlgItemText(hDlg, ID_COMBO4, mount_point, _countof(mount_point));
			GetDlgItemText(hDlg, ID_EDIT6, run_object, _countof(run_object));

			// manage controls activation
			EnableWindow(GetDlgItem(hDlg, ID_TEXT6), item_enable);
			EnableWindow(hwnd_combo3, item_enable);
			EnableWindow(GetDlgItem(hDlg, ID_TEXT7), item_enable);
			EnableWindow(hwnd_edit2, item_enable);
			if (LOWORD(wParam) == ID_COMBO4) {
				if (HIWORD(wParam) == CBN_SELCHANGE)
					SendMessage(combo4.hwndCombo, CB_GETLBTEXT, SendMessage(combo4.hwndCombo, CB_GETCURSEL, 0, 0), (LPARAM)mount_point);
				EnableWindow(hwnd_pbutton7, is_AIM_device(mount_point));
			}
			EnableWindow(hwnd_check4, item_enable & !dynamic);
			EnableWindow(hwnd_check5, item_enable & !fsys.filesystem);
			EnableWindow(GetDlgItem(hDlg, ID_CHECK12), sector_size_enabled);
			EnableWindow(GetDlgItem(hDlg, ID_PBUTTON9), dynamic);
			EnableWindow(hwnd_rb3, dynamic & large_page_support_ok);
			EnableWindow(hwnd_combo_numa, dynamic);

			if ((LOWORD(wParam) == ID_RB2 || LOWORD(wParam) == ID_RB3) && SeLockMemoryPrivilege_required())
				CheckRadioButton(hDlg, ID_RB1, ID_RB3, ID_RB1);

			if (LOWORD(wParam) == ID_PBUTTON5) {
				ofn.hwndOwner = hDlg;
				ofn.lpstrFile = run_object;
				ofn.nMaxFile = _countof(run_object);
				ofn.Flags = OFN_PATHMUSTEXIST;
				GetOpenFileName(&ofn);
				if (run_object[0])
					SetDlgItemText(hDlg, ID_EDIT6, run_object);
			}

			if (LOWORD(wParam) == ID_PBUTTON2) {
				GetTempPath(MAX_PATH+1, temp_str);
				wcscat(temp_str, L"AIM");
				_snwprintf(text, _countof(text), L"cmd /c \"aim_ll 2>\"%s\"&notepad \"%s\"&del \"%s\"\"", temp_str, temp_str, temp_str);
				start_process(text, FALSE);
			}

			if (LOWORD(wParam) == ID_PBUTTON7) {
				init2_ok = apply_ok = FALSE;
				CreateThread(NULL, 0, UnmountMP, NULL, 0, NULL);
			}

			if (LOWORD(wParam) == ID_PBUTTON8) {
				ZeroMemory(&bi, sizeof bi);
				bi.hwndOwner = hDlg;
				bi.pszDisplayName = mount_point;
				bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_USENEWUI;
				pid_folder = SHBrowseForFolder(&bi);
				if (pid_folder) {
					SHGetPathFromIDList(pid_folder, mount_point);
					SetDlgItemText(hDlg, ID_COMBO4, mount_point);
				}
				else
					GetDlgItemText(hDlg, ID_COMBO4, mount_point, _countof(mount_point));
			}

			if (LOWORD(wParam) == ID_PBUTTON9)
				DialogBox(hinst, L"DYN_DLG", hwnd[0], DynProc);

			return TRUE;

		case WM_ENDSESSION:
			configure_services_and_exit();

		default:
			return FALSE;
	}
}

static INT_PTR __stdcall Tab3Proc(HWND hDlg, UINT Msg, WPARAM wParam, LPARAM lParam)
{
	BROWSEINFO bi;
	LPITEMIDLIST pid_folder; // PIDLIST_ABSOLUTE on MSDN
	TOOLINFO ti;
	DWORD attrib;
	BOOL sync_active;
	int i;

	switch (Msg)
	{
		case WM_TIMER:
			if (wParam == 2) update_sync_status_dialog(hDlg);
			return TRUE;

		case WM_INITDIALOG:
			hwnd[3] = hDlg;

			// add tooltips
			ttip_on_disabled_ctrl = TRUE;
			ti.hwnd = hDlg;
			ti.uId = ID_EDIT3;
			hwnd_edit3 = add_tooltip(&ti);
			ti.uId = ID_CHECK8;
			hwnd_check8 = add_tooltip(&ti);
			ti.uId = ID_EDIT5;
			hwnd_edit5 = add_tooltip(&ti);
			ti.uId = ID_PBUTTON2;
			hwnd_pbutton2 = add_tooltip(&ti);

			// set localized strings
			if (t[0]) {
				SetDlgItemText(hDlg, ID_TITLE, t[TITLE]);
				SetDlgItemText(hDlg, ID_TEXT2, t[TAB3_1]);
				SetDlgItemText(hDlg, ID_CHECK8, t[TAB3_2]);
				SetDlgItemText(hDlg, ID_CHECK9, t[TAB3_3]);
				SetDlgItemText(hDlg, ID_CHECK10, t[TAB3_4]);
				SetDlgItemText(hDlg, ID_TEXT8, t[TAB3_5]);
				SetDlgItemText(hDlg, ID_PBUTTON2, t[TAB3_6]);
				SetDlgItemText(hDlg, ID_TEXT1, t[MSG_0]);
			}

			// initialize controls
			SendMessage(hwnd_edit3, EM_SETLIMITTEXT, _countof(image_file) - 2, 0);
			SetDlgItemText(hDlg, ID_EDIT3, image_file);

			for (i = 0; i < 3; i++)
				CheckDlgButton(hDlg, ID_CHECK8 + i, (sync_flags >> i) & 1);
			CheckDlgButton(hDlg, ID_CHECK13, (sync_flags >> 4) & 1);
			SetDlgItemTextW(hDlg, ID_CHECK13, L"Sync on sleep/hibernate (best effort)");

			SendMessage(hwnd_edit5, EM_SETLIMITTEXT, _countof(sync_excluded) - 1, 0);
			SetDlgItemText(hDlg, ID_EDIT5, sync_excluded);

			hwnd_sync_interval = GetDlgItem(hDlg, ID_COMBO6);
			SendMessage(hwnd_sync_interval, CB_ADDSTRING, 0, (LPARAM)L"Disabled");
			SendMessage(hwnd_sync_interval, CB_ADDSTRING, 0, (LPARAM)L"Every 5 minutes");
			SendMessage(hwnd_sync_interval, CB_ADDSTRING, 0, (LPARAM)L"Every 15 minutes");
			SendMessage(hwnd_sync_interval, CB_ADDSTRING, 0, (LPARAM)L"Every 30 minutes");
			SendMessage(hwnd_sync_interval, CB_ADDSTRING, 0, (LPARAM)L"Every 60 minutes");
			for (i = 0; i < _countof(sync_interval_values); i++)
				if (sync_interval == sync_interval_values[i]) break;
			SendMessage(hwnd_sync_interval, CB_SETCURSEL, i < _countof(sync_interval_values) ? i : 0, 0);
			if (i >= _countof(sync_interval_values)) sync_interval = 0;
			update_sync_status_dialog(hDlg);

			init3_ok = TRUE;
			return TRUE;

		case WM_NOTIFY:
			if (((NMHDR*)lParam)->code == TTN_GETDISPINFO) {
				if (((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_edit3)
					((NMTTDISPINFO*)lParam)->lpszText = t[TTIP3_1];
				if (((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_check8 || ((NMHDR*)lParam)->idFrom == ID_CHECK8)
					((NMTTDISPINFO*)lParam)->lpszText = t[TTIP3_2];
				if (((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_edit5 || ((NMHDR*)lParam)->idFrom == ID_EDIT5)
					((NMTTDISPINFO*)lParam)->lpszText = t[TTIP3_3];
				if (((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_pbutton2 || ((NMHDR*)lParam)->idFrom == ID_PBUTTON2)
					((NMTTDISPINFO*)lParam)->lpszText = t[TTIP3_4];
			}
			if (((NMHDR*)lParam)->code == PSN_SETACTIVE) {
				SetTimer(hDlg, 2, 2000, NULL);
				update_sync_status_dialog(hDlg);
			}
			if (((NMHDR*)lParam)->code == PSN_KILLACTIVE) KillTimer(hDlg, 2);
			if (((NMHDR*)lParam)->code != PSN_SETACTIVE) return TRUE;
			wParam = 0;

		case WM_COMMAND:
			if (!init3_ok) return FALSE;

			if ((LOWORD(wParam) == ID_EDIT3 && HIWORD(wParam) == EN_CHANGE)) {
				GetDlgItemText(hDlg, ID_EDIT3, image_file, _countof(image_file) - 1);
				attrib = GetFileAttributes(image_file);
				mount_dir = attrib != INVALID_FILE_ATTRIBUTES && attrib & FILE_ATTRIBUTE_DIRECTORY;
				mount_file = !(attrib & FILE_ATTRIBUTE_DIRECTORY);
				item_enable = !mount_file;
			}
			EnableWindow(hwnd_check8, image_file[0]);
			EnableWindow(GetDlgItem(hDlg, ID_CHECK13), image_file[0]);

			sync_flags = IsDlgButtonChecked(hDlg, ID_CHECK8);
			if (LOWORD(wParam) == ID_CHECK8 && sync_flags && is_faststartup_enabled())
				DialogBox(hinst, L"WARN_DLG", hwnd[0], WarnProc);

			if (LOWORD(wParam) == ID_COMBO6 && HIWORD(wParam) == CBN_SELCHANGE) {
				int selection = (int)SendMessage(hwnd_sync_interval, CB_GETCURSEL, 0, 0);
				sync_interval = selection >= 0 && selection < _countof(sync_interval_values) ? sync_interval_values[selection] : 0;
			}
			sync_active = (sync_flags || IsDlgButtonChecked(hDlg, ID_CHECK13) || sync_interval) && image_file[0];
			EnableWindow(hwnd_sync_interval, image_file[0]);
			EnableWindow(GetDlgItem(hDlg, ID_CHECK9), sync_active);
			EnableWindow(GetDlgItem(hDlg, ID_CHECK10), sync_active);
			EnableWindow(GetDlgItem(hDlg, ID_TEXT8), sync_active);
			EnableWindow(hwnd_edit5, sync_active);
			EnableWindow(hwnd_pbutton2, sync_active);
			sync_flags += (IsDlgButtonChecked(hDlg, ID_CHECK9) << 1) + (IsDlgButtonChecked(hDlg, ID_CHECK10) << 2) +
				(IsDlgButtonChecked(hDlg, ID_CHECK13) << 4);

			if (LOWORD(wParam) == ID_PBUTTON1) {
				ZeroMemory(&bi, sizeof bi);
				bi.hwndOwner = hDlg;
				bi.pszDisplayName = image_file;
				bi.ulFlags = BIF_BROWSEINCLUDEFILES | BIF_RETURNONLYFSDIRS | BIF_USENEWUI;
				pid_folder = SHBrowseForFolder(&bi);
				if (pid_folder) {
					SHGetPathFromIDList(pid_folder, image_file);
					SetDlgItemText(hDlg, ID_EDIT3, image_file);
				}
				else
					GetDlgItemText(hDlg, ID_EDIT3, image_file, _countof(image_file) - 1);
			}

			if ((LOWORD(wParam) == ID_EDIT5 && HIWORD(wParam) == EN_CHANGE))
				GetDlgItemText(hDlg, ID_EDIT5, sync_excluded, _countof(sync_excluded));

			if (LOWORD(wParam) == ID_PBUTTON2) {
				init1_ok = init2_ok = init3_ok = apply_ok = FALSE;
				CreateThread(NULL, 0, SyncThread, NULL, 0, NULL);
			}

			return TRUE;

		case WM_PAINT:
			circ_draw(hDlg);
			return TRUE;

		case WM_DESTROY:
			KillTimer(hDlg, 2);
			return TRUE;

		case WM_ENDSESSION:
			configure_services_and_exit();

		default:
			return FALSE;
	}
}


static INT_PTR __stdcall Tab4Proc(HWND hDlg, UINT Msg, WPARAM wParam, LPARAM lParam)
{
    switch (Msg) {
    case WM_INITDIALOG:
        hwnd[4] = hDlg;
        SetDlgItemText(hDlg, ID_MON_RESIZE_MB, L"1024");
        monitor_open_mapping();
        monitor_update_dialog(hDlg);
        return TRUE;

    case WM_DRAWITEM:
        if (lParam && ((DRAWITEMSTRUCT*)lParam)->CtlID == ID_MON_GAUGE) {
            monitor_draw_allocation_gauge((const DRAWITEMSTRUCT*)lParam);
            return TRUE;
        }
        return FALSE;

    case WM_TIMER:
        if (wParam == 1) monitor_update_dialog(hDlg);
        return TRUE;

    case WM_COMMAND:
        if (LOWORD(wParam) == ID_MON_RESIZE_GO && HIWORD(wParam) == BN_CLICKED) {
            if (!monitor_view) monitor_open_mapping();
            monitor_submit_resize(hDlg);
            return TRUE;
        }
        return FALSE;

    case WM_NOTIFY:
        if (((NMHDR*)lParam)->code == PSN_SETACTIVE) {
            monitor_open_mapping();
            monitor_update_dialog(hDlg);
            SetTimer(hDlg, 1, 1000, NULL);
            SetWindowLongPtr(hDlg, DWLP_MSGRESULT, 0);
            return TRUE;
        }
        if (((NMHDR*)lParam)->code == PSN_KILLACTIVE) {
            KillTimer(hDlg, 1);
            SetWindowLongPtr(hDlg, DWLP_MSGRESULT, FALSE);
            return TRUE;
        }
        return FALSE;

    case WM_DESTROY:
        KillTimer(hDlg, 1);
        monitor_close_mapping();
        return TRUE;

    case WM_ENDSESSION:
        configure_services_and_exit();
        return TRUE;

    default:
        return FALSE;
    }
}

static void disp_message(WCHAR *disp_text, WCHAR *arg)
{
	DWORD dw;

	_snwprintf(TTip_txt, _countof(TTip_txt) - 1, disp_text, arg);
	WTSSendMessage(WTS_CURRENT_SERVER_HANDLE, WTSGetActiveConsoleSessionId(), L"AIM Toolkit", 24, TTip_txt, (wcslen(TTip_txt) + 1) * sizeof(WCHAR), MB_OK | MB_ICONERROR, 0, &dw, FALSE);
}

static DWORD __stdcall HandlerEx(DWORD dwControl, DWORD dwEventType, LPVOID lpEventData, LPVOID lpContext)
{
	switch (dwControl)
	{
		case SERVICE_CONTROL_STOP:
			SvcStatus.dwCurrentState = SERVICE_STOPPED;
			SetServiceStatus(SvcStatusHandle, &SvcStatus);
			ExitProcess(0);

		case SERVICE_CONTROL_INTERROGATE:
			return NO_ERROR;

		default:
			return ERROR_CALL_NOT_IMPLEMENTED;
	}
}

static void __stdcall SvcMain(DWORD dwArgc, LPTSTR *lpszArgv)
{
	WCHAR cmd_line[2 * MAX_PATH + 400];
	WCHAR drive[4];
	DWORD exit_code, id, attrib, data_size;
	FS_DATA reg_fsys;
	DWORD reg_drive_size, reg_unit, reg_dynamic, reg_wanted_drive, reg_temp_folder, reg_cluster, reg_quick_format, reg_awealloc, reg_rem, reg_sector_size;
	DWORD reg_dyn_method, reg_clean_ratio, reg_clean_timer, reg_max_activity, reg_block_size, reg_numa_node;
	WCHAR reg_label[33], reg_mount_point[MAX_PATH], reg_image_file[MAX_PATH + 1], reg_run_object[MAX_PATH];
    WCHAR reg_auto_folders[AIMTK_AUTO_FOLDER_LIST_MAX_CHARS];
	WCHAR *current_MP, *key_name_ptr;
	BOOL reg_mount_file, reg_mount_dir, trim_ok;
	HANDLE h, h_ffv, h_vol;
	DWORD dw, n_device, n_disk = -1, flags, s;
	ULONGLONG size_byte;
	DRIVE_LAYOUT_INFORMATION drv_layout = {1};
	VOLUME_DISK_EXTENTS disk_extent;
	SET_DISK_ATTRIBUTES disk_attrib = {sizeof(SET_DISK_ATTRIBUTES)};
	WCHAR vol[MAX_PATH + 1], path_vol[MAX_PATH + 8];
	SHELLEXECUTEINFO ShExInf = {sizeof ShExInf};
	STARTUPINFO si = {sizeof si};
	PROCESS_INFORMATION pi;
	int i;

	SvcStatusHandle = RegisterServiceCtrlHandlerEx(L"", HandlerEx, NULL);
	SetServiceStatus(SvcStatusHandle, &SvcStatus);

	switch (dwArgc) {
	case 3:
		_snwprintf(cmd_line, _countof(cmd_line) - 1, L"RamDyn \"%s\" %s", lpszArgv[1], lpszArgv[2]);
		cmd_line[_countof(cmd_line) - 1] = 0;
		if (CreateProcess(NULL, cmd_line, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
			for (;;) {
				Sleep(100);
				GetExitCodeProcess(pi.hProcess, &exit_code);
				if (exit_code != STILL_ACTIVE) break;
				if ((h = (HANDLE)ImScsiOpenDeviceByMountPoint(lpszArgv[1], 0)) != INVALID_HANDLE_VALUE) {
					CloseHandle(h);
					break;
				}
			}
			CloseHandle(pi.hProcess);
			CloseHandle(pi.hThread);
		}
		h = OpenEventA(EVENT_MODIFY_STATE, FALSE, "Global\\RamDynSvcEvent");
		SetEvent(h);
		CloseHandle(h);
		break;

	case 2:
		ShExInf.fMask = SEE_MASK_NOASYNC;
		ShExInf.lpVerb = NULL;
		ShExInf.lpFile = lpszArgv[1];
		ShExInf.nShow = SW_SHOWNORMAL;
		ShellExecuteEx(&ShExInf);
		break;

	default:
		reg_unit = 1;
		reg_dynamic = FALSE;
		reg_fsys.l = 0;
		reg_temp_folder = TRUE;
		reg_cluster = 0;
		wcscpy(reg_label, L"RamDisk");
		reg_quick_format = TRUE;
		reg_awealloc = FALSE;
		reg_rem = FALSE;
		reg_sector_size = 512;
		reg_dyn_method = 0;
		reg_clean_ratio = 10;
		reg_clean_timer = 10;
		reg_max_activity = 10;
		reg_block_size = 20;
		reg_numa_node = AIMTK_NUMA_NODE_DEFAULT;
		wcscpy(reg_auto_folders, AIMTK_DEFAULT_AUTO_FOLDER_LIST);
		reg_mount_point[0] = 0;
		reg_image_file[0] = 0;
		reg_run_object[0] = 0;
		trim_ok = is_trim_enabled();

		key_name[1] = '_';
		for (key_name[0] = '0'; key_name[0] <= 'Z'; key_name[0] == '9' ? key_name[0] = 'A' : key_name[0]++) {
			reg_numa_node = AIMTK_NUMA_NODE_DEFAULT;
			if (param_reg_query_dword(L"DriveSize", &reg_drive_size) == ERROR_SUCCESS) {
				reg_wanted_drive = key_name[0];
				param_reg_query_dword(L"Unit", &reg_unit);
				param_reg_query_dword(L"Dynamic", &reg_dynamic);
				param_reg_query_dword(L"FileSystem", (DWORD*)&reg_fsys);
				param_reg_query_dword(L"TempFolder", &reg_temp_folder);
                wcscpy(&key_name[2], L"AutoFolders");
                if (!read_auto_folder_setting(registry_key, key_name,
                        reg_auto_folders, _countof(reg_auto_folders)) &&
                    !read_auto_folder_setting(registry_key, L"AutoFolders",
                        reg_auto_folders, _countof(reg_auto_folders)))
                    wcscpy(reg_auto_folders, AIMTK_DEFAULT_AUTO_FOLDER_LIST);
				param_reg_query_dword(L"Cluster", &reg_cluster);
				wcscpy(&key_name[2], L"Label");
				data_size = sizeof reg_label;
				RegQueryValueEx(registry_key, key_name, NULL, NULL, (void*)&reg_label, &data_size);
				param_reg_query_dword(L"QuickFormat", &reg_quick_format);
				param_reg_query_dword(L"Awealloc", &reg_awealloc);
				param_reg_query_dword(L"Removable", &reg_rem);
				param_reg_query_dword(L"SectorSize", &reg_sector_size);
				param_reg_query_dword(L"DynMethod", &reg_dyn_method);
				param_reg_query_dword(L"CleanRatio", &reg_clean_ratio);
				param_reg_query_dword(L"CleanTimer", &reg_clean_timer);
				param_reg_query_dword(L"MaxActivity", &reg_max_activity);
				param_reg_query_dword(L"BlockSize", &reg_block_size);
				param_reg_query_dword(L"NumaNode", &reg_numa_node);
				wcscpy(&key_name[2], L"RDMountPoint");
				data_size = sizeof reg_mount_point;
				RegQueryValueEx(registry_key, key_name, NULL, NULL, (void*)&reg_mount_point, &data_size);
				wcscpy(&key_name[2], L"ImageFile");
				data_size = sizeof reg_image_file;
				RegQueryValueEx(registry_key, key_name, NULL, NULL, (void*)&reg_image_file, &data_size);
				wcscpy(&key_name[2], L"RunObject");
				data_size = sizeof reg_run_object;
				RegQueryValueEx(registry_key, key_name, NULL, NULL, (void*)&reg_run_object, &data_size);
				param_reg_query_dword(L"SyncFlags", &reg_sync_flags);
				key_name_ptr = key_name;
			} else if (key_name[0] == wanted_drive && mount_current) {
				reg_drive_size = drive_size;
				reg_unit = unit;
				reg_dynamic = dynamic;
				reg_wanted_drive = wanted_drive;
				reg_fsys.l = fsys.l;
				reg_temp_folder = temp_folder;
                wcscpy(reg_auto_folders, auto_folders);
				reg_cluster = cluster;
				wcscpy(reg_label, label);
				reg_quick_format = quick_format;
				reg_awealloc = awealloc;
				reg_rem = rem;
				reg_sector_size = sector_size;
				reg_dyn_method = dyn_method;
				reg_clean_ratio = clean_ratio;
				reg_clean_timer = clean_timer;
				reg_max_activity = max_activity;
				reg_block_size = block_size;
				reg_numa_node = numa_node;
				wcscpy(reg_image_file, image_file);
				wcscpy(reg_run_object, run_object);
				reg_sync_flags = sync_flags;
				key_name_ptr = &key_name[2];
				wcscpy(&key_name[2], L"SyncFlags");
			} else continue;

			// prevent data from being deleted in source if xcopy has not finished
			reg_sync_flags &= ~8;
			if (reg_sync_flags & 1) reg_set_dword(key_name_ptr, &reg_sync_flags);

			attrib = GetFileAttributes(reg_image_file);
			reg_mount_dir = attrib != INVALID_FILE_ATTRIBUTES && attrib & FILE_ATTRIBUTE_DIRECTORY;
			reg_mount_file = !(attrib & FILE_ATTRIBUTE_DIRECTORY);

			drive[1] = L':';
			drive[2] = 0;
			if (key_name[0] <= '9') {
				current_MP = reg_mount_point;
				delete_reparse_point(current_MP);
			} else {
				drive[0] = reg_wanted_drive;
				current_MP = drive;
				if (PathFileExists(drive) || GetLastError() != ERROR_PATH_NOT_FOUND) continue;
			}

			if (reg_fsys.filesystem) reg_label[11] = 0;
			if (reg_dynamic) {
				i = _snwprintf(cmd_line, MAX_PATH + 11, L"RamDyn \"%s\" ", current_MP);
				if (reg_mount_file) i += _snwprintf(&cmd_line[i], MAX_PATH, L"\"%s\" ", reg_image_file);
				else i += _snwprintf(&cmd_line[i], 21, L"%llu ", (ULONGLONG)reg_drive_size << (reg_unit * 10));
				if (reg_dyn_method == 1 || (!reg_dyn_method && !reg_fsys.filesystem && trim_ok)) i += _snwprintf(&cmd_line[i], 4, L"-1 ");
				else i += _snwprintf(&cmd_line[i], 34, L"%u %u %u ", reg_clean_ratio, reg_clean_timer, reg_max_activity);
				_snwprintf(&cmd_line[i], 320, L"%u %u \"/fs:%s %S%S\" \"%s\" %u %u %ld", reg_awealloc, reg_block_size, filesystem_list[reg_fsys.filesystem], compress_list[reg_fsys.l == 0x100], cluster_list[reg_cluster], reg_label, reg_sector_size, reg_rem, (LONG)reg_numa_node);
				if (CreateProcess(NULL, cmd_line, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
					for (;;) {
						Sleep(100);
						GetExitCodeProcess(pi.hProcess, &data_size);
						if (data_size != STILL_ACTIVE) break;
						if ((h = (HANDLE)ImScsiOpenDeviceByMountPoint(current_MP, 0)) != INVALID_HANDLE_VALUE) {
							CloseHandle(h);
							break;
						}
					}
					CloseHandle(pi.hProcess);
					CloseHandle(pi.hThread);
				}
				if (reg_mount_file) {
					reg_sync_flags |= 8;
					goto data_ok;
				}
				_snwprintf(path_vol, _countof(path_vol), L"%s\\", current_MP);
			} else {
				for (i = 0; i < 20; i++) {
					n_device = IMSCSI_AUTO_DEVICE_NUMBER;
					size_byte = reg_dynamic || reg_mount_file ? 0 : ((ULONGLONG)reg_drive_size << ((reg_unit + 1) * 10)) + MBR_SPACE;
					s = reg_sector_size;
					flags = reg_awealloc ? IMSCSI_DEVICE_TYPE_HD | IMSCSI_TYPE_FILE | IMSCSI_FILE_TYPE_AWEALLOC : IMSCSI_DEVICE_TYPE_HD | IMSCSI_TYPE_VM;
					if (reg_rem) flags |= IMSCSI_OPTION_REMOVABLE;
					if (ImScsiCreateDevice(NULL, INVALID_HANDLE_VALUE, (DEVICE_NUMBER*)&n_device, (LARGE_INTEGER*)&size_byte, &s, NULL, &flags, reg_mount_file ? reg_image_file : NULL, FALSE, NULL, FALSE)) goto svc_create_ok;
					Sleep(500);
				}
				disp_message(L"AIMtkRD: disk cannot be created (%s)", current_MP);
				continue;
svc_create_ok:
				while ((h = (HANDLE)ImScsiOpenDiskByDeviceNumber((DEVICE_NUMBER)n_device, IMSCSI_ANY_PORT_NUMBER, &n_disk)) == INVALID_HANDLE_VALUE) {
					Sleep(200); ImScsiRescanScsiAdapter();
				}
				disk_attrib.AttributesMask = DISK_ATTRIBUTE_OFFLINE | DISK_ATTRIBUTE_READ_ONLY;
				DeviceIoControl(h, IOCTL_DISK_SET_DISK_ATTRIBUTES, &disk_attrib, sizeof disk_attrib, NULL, 0, &dw, NULL);
				if (!reg_mount_file) {
					drv_layout.Signature = crc32(current_MP, wcslen(current_MP) * sizeof(WCHAR));
					drv_layout.PartitionEntry[0].StartingOffset.QuadPart = MBR_SPACE;
					drv_layout.PartitionEntry[0].PartitionLength.QuadPart = size_byte - MBR_SPACE;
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
									if (GetVolumePathNamesForVolumeName(vol, path_vol, _countof(path_vol), &dw))
										DeleteVolumeMountPoint(path_vol);
									DeviceIoControl(h_vol, IOCTL_VOLUME_ONLINE, NULL, 0, NULL, 0, &dw, NULL);
									CloseHandle(h_vol);
									FindVolumeClose(h_ffv);
									goto svc_format;
								}
								CloseHandle(h_vol);
							}
						} while (FindNextVolume(h_ffv, vol, _countof(vol)));
						FindVolumeClose(h_ffv);
					}
					Sleep(100);
					if (i % 80 == 79) ImScsiRescanScsiAdapter();
				}
				disp_message(L"AIMtkRD: cannot find volume (%s)", current_MP);
				continue;
svc_format:
				if (!reg_mount_file && !GetVolumeInformation(vol, NULL, 0, NULL, NULL, NULL, NULL, 0)) {
					vol[48] = 0;
					_snwprintf(cmd_line, _countof(cmd_line), L"format.com %s /fs:%s %S%S%S /y", vol, filesystem_list[reg_fsys.filesystem], compress_list[reg_fsys.l == 0x100], quickf_list[reg_quick_format], cluster_list[reg_cluster]);
					start_process(cmd_line, TRUE);
				}
				vol[48] = '\\';
				_snwprintf(path_vol, MAX_PATH + 1, L"%s\\", current_MP);
				SetVolumeMountPoint(path_vol, vol);
				SetVolumeLabel(vol, reg_label);
			}

			for (i = 0; i < 100; i++) {
				if (GetVolumeInformation(path_vol, NULL, 0, &id, NULL, NULL, NULL, 0)) break;
				Sleep(100);
			}
			if (i == 100) continue;
			wcscpy(&key_name[2], L"VolumeID");
			reg_set_dword(key_name_ptr, &id);
			if (reg_mount_file) {
				reg_sync_flags |= 8;
				goto data_ok;
			}

			if (reg_temp_folder && !create_ramdisk_standard_folders(path_vol, reg_auto_folders)) {
				disp_message(L"AIMtkRD: cannot create standard TEMP/cache folders on %s",
					current_MP);
				continue;
			}

			if (reg_mount_dir) {
				PathAddBackslash(reg_image_file);
				_snwprintf(cmd_line, _countof(cmd_line), L"xcopy \"%s*\" \"%s\" /e /c /q /h /k /y /b", reg_image_file, current_MP);
				if (!reg_fsys.filesystem) wcscat(cmd_line, L" /x");
				if (!start_process(cmd_line, TRUE))
					reg_sync_flags |= 8;
				if ((reg_sync_flags & 3) == 3 && reg_image_file[0]) {
					_snwprintf(cmd_line, _countof(cmd_line), L"attrib -a \"%s\\*\" /s /l", current_MP);
					start_process(cmd_line, FALSE);
				}
			}

data_ok:
			if (reg_sync_flags & 9) {
				wcscpy(&key_name[2], L"SyncFlags");
				reg_set_dword(key_name_ptr, &reg_sync_flags);
			}

			if (reg_run_object[0]) {
				ShExInf.fMask = SEE_MASK_NOASYNC;
				ShExInf.lpVerb = NULL;
				ShExInf.lpFile = reg_run_object;
				ShExInf.nShow = SW_SHOWNORMAL;
				ShellExecuteEx(&ShExInf);
			}
		}
		dw = 0;
		reg_query_dword(L"RunShellHWDetection", &dw);
		if (dw) {
			h_ShellHWDetection = OpenService(h_scman, L"ShellHWDetection", SERVICE_START);
			StartService(h_ShellHWDetection, 0, NULL);
			CloseServiceHandle(h_ShellHWDetection);
		}
	}

	SvcStatus.dwCurrentState = SERVICE_STOPPED;
	SetServiceStatus(SvcStatusHandle, &SvcStatus);
}


int __stdcall wWinMain(HINSTANCE hinstance, HINSTANCE hPrevInstance, LPWSTR lpCmdLine, int nCmdShow)
{
	PROPSHEETPAGE psp[4];
	PROPSHEETHEADER psh = {sizeof psh};
	HMODULE h_aimapi;
	unsigned char sid[SECURITY_MAX_SID_SIZE];
	DWORD sid_size = sizeof sid;
	PACL pACL = NULL;
	EXPLICIT_ACCESS ea = {GENERIC_ALL, SET_ACCESS, SUB_CONTAINERS_AND_OBJECTS_INHERIT, {NULL, NO_MULTIPLE_TRUSTEE, TRUSTEE_IS_SID, TRUSTEE_IS_WELL_KNOWN_GROUP, (LPTSTR)sid}};
	SECURITY_DESCRIPTOR sd;
	SERVICE_DESCRIPTION svc_description;
	SERVICE_STATUS ss;
	DWORD data_size, dw;
	int argc;
	WCHAR **argv;
	SERVICE_TABLE_ENTRY DispatchTable[] = {{L"", SvcMain}, {NULL, NULL}};
	OSVERSIONINFOW os_ver = {sizeof(OSVERSIONINFOW)};

	argv = CommandLineToArgvW(GetCommandLine(), &argc);

	// load default values
	wcscpy(label, L"RamDisk");
    wcscpy(auto_folders, AIMTK_DEFAULT_AUTO_FOLDER_LIST);
	wcscpy(sync_excluded, L"Temp\r\nSystem Volume Information");

	// get registry values
	if (RegCreateKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\AIM-tk", 0, NULL, REG_OPTION_NON_VOLATILE, KEY_ALL_ACCESS, NULL, &registry_key, NULL) != ERROR_SUCCESS)
		RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\AIM-tk", 0, KEY_QUERY_VALUE, &registry_key);
	reg_query_dword(L"DriveSize", &drive_size);
	reg_query_dword(L"Unit", &unit);
	reg_query_dword(L"Dynamic", &dynamic);
	reg_query_dword(L"WantedDrive", &wanted_drive);
	reg_query_dword(L"FileSystem", (DWORD*)&fsys);
	if (reg_query_dword(L"WinBoot", &win_boot) == ERROR_SUCCESS) mount_current = win_boot;
	reg_query_dword(L"TempFolder", &temp_folder);
    if (!read_auto_folder_setting(registry_key, L"AutoFolders",
            auto_folders, _countof(auto_folders)))
        wcscpy(auto_folders, AIMTK_DEFAULT_AUTO_FOLDER_LIST);
	reg_query_dword(L"Cluster", &cluster);
	data_size = sizeof label;
	RegQueryValueEx(registry_key, L"Label", NULL, NULL, (void*)&label, &data_size);
	reg_query_dword(L"QuickFormat", &quick_format);
	reg_query_dword(L"Awealloc", &awealloc);
	reg_query_dword(L"Removable", &rem);
	reg_query_dword(L"SectorSize", &sector_size);
	reg_query_dword(L"DynMethod", &dyn_method);
	reg_query_dword(L"CleanRatio", &clean_ratio);
	reg_query_dword(L"CleanTimer", &clean_timer);
	reg_query_dword(L"MaxActivity", &max_activity);
	reg_query_dword(L"BlockSize", &block_size);
	reg_query_dword(L"NumaNode", &numa_node);
	reg_query_dword(L"RDUseMP", &use_mount_point);
	data_size = sizeof mount_point;
	RegQueryValueEx(registry_key, L"RDMountPoint", NULL, NULL, (void*)&mount_point, &data_size);
	data_size = sizeof run_object;
	RegQueryValueEx(registry_key, L"RunObject", NULL, NULL, (void*)&run_object, &data_size);
	data_size = sizeof image_file;
	RegQueryValueEx(registry_key, L"ImageFile", NULL, NULL, (void*)&image_file, &data_size);
	reg_query_dword(L"SyncFlags", &sync_flags);
	reg_query_dword(L"SyncInterval", &sync_interval);
	data_size = sizeof sync_excluded;
	RegQueryValueEx(registry_key, L"SyncExcluded", NULL, NULL, (void*)&sync_excluded, &data_size);
	reg_query_dword(L"RDMountCurrent", &mount_current);
	reg_query_dword(L"ShowExplorer", &show_explorer);

	reg_use_MP = use_mount_point;
	reg_image_file = image_file[0];
	reg_sync_flags = sync_flags;
	dw = GetFileAttributes(image_file);
	mount_dir = dw != INVALID_FILE_ATTRIBUTES && dw & FILE_ATTRIBUTE_DIRECTORY;
	mount_file = !(dw & FILE_ATTRIBUTE_DIRECTORY);

	// access rights of Temp folder
	CreateWellKnownSid(WinWorldSid, NULL, (SID*)sid, &sid_size);
	SetEntriesInAcl(1, &ea, NULL, &pACL);
	InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION);
	SetSecurityDescriptorDacl(&sd, TRUE, pACL, FALSE);
	sa.nLength = sizeof sa;
	sa.lpSecurityDescriptor = &sd;
	sa.bInheritHandle = FALSE;

	h_aimapi = LoadLibraryA("aimapi.dll");
	if (!h_aimapi && argc > 1 && (!wcscmp(argv[1], L"SVC") || !wcscmp(argv[1], L"UAC")))
		disp_message(L"Warning: cannot find aimapi.dll.", NULL);
	ImScsiOpenDeviceByMountPoint = (void*)GetProcAddress(h_aimapi, "ImScsiOpenDeviceByMountPoint");
	ImScsiGetDeviceNumbersForVolumeEx = (void*)GetProcAddress(h_aimapi, "ImScsiGetDeviceNumbersForVolumeEx");
	ImScsiCreateDevice = (void*)GetProcAddress(h_aimapi, "ImScsiCreateDevice");
	ImScsiOpenDiskByDeviceNumber = (void*)GetProcAddress(h_aimapi, "ImScsiOpenDiskByDeviceNumber");
	ImScsiRescanScsiAdapter = (void*)GetProcAddress(h_aimapi, "ImScsiRescanScsiAdapter");

	if (argc > 1 && !wcscmp(argv[1], L"SVC")) {
		StartServiceCtrlDispatcher(DispatchTable);
		ExitProcess(0);
	}

	if (argc <= 1 || wcscmp(argv[1], L"UAC")) {
		// send non-elevated drive list to the elevated process
		_snwprintf(label, _countof(label), L"UAC %d", GetLogicalDrives());
		ShellExecute(NULL, L"runas", argv[0], label, NULL, SW_SHOWDEFAULT);
		ExitProcess(0);
	}

	mask0 = _wtoi(argv[2]);

	hinst = GetModuleHandle(NULL);
	hIcon = LoadImage(hinst, MAKEINTRESOURCE(1), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE);
	hIcon_warn = LoadImage(NULL, MAKEINTRESOURCE(OIC_WARNING), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE | LR_SHARED);

	GetModuleFileName(NULL, svc_cmd_line, MAX_PATH);
	wcscpy(hlp_svc_path, svc_cmd_line);
	PathQuoteSpaces(svc_cmd_line);
	wcscat(svc_cmd_line, L" SVC");
	PathRemoveFileSpec(hlp_svc_path);
	PathAddBackslash(hlp_svc_path);
	SetCurrentDirectory(hlp_svc_path);
	wcscat(hlp_svc_path, L"AIMtk-svc.exe");
	if (!load_lang()) {
		MessageBoxA(NULL, "Cannot load a complete translation table from lang.txt. Restore the original file and restart AIM Toolkit.", "AIM Toolkit", MB_ICONERROR);
		return 1;
	}

	h_scman = OpenSCManager(NULL, NULL, SC_MANAGER_CONNECT | SC_MANAGER_CREATE_SERVICE);
	if ((h_svc = OpenService(h_scman, L"AIMtkRD", SERVICE_CHANGE_CONFIG | SERVICE_START | DELETE)))
		ChangeServiceConfig(h_svc, SERVICE_WIN32_OWN_PROCESS, SERVICE_NO_CHANGE, SERVICE_ERROR_NORMAL, svc_cmd_line, NULL, NULL, L"phdskmnt\0", NULL, NULL, NULL);
	else {
		h_svc = CreateService(h_scman, L"AIMtkRD", L"AIM Toolkit RamDisk starter", SERVICE_CHANGE_CONFIG | SERVICE_START | DELETE, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
							  svc_cmd_line, NULL, NULL, L"phdskmnt\0", NULL, NULL);
		if (h_svc) {
			svc_description.lpDescription = L"Mounts a RamDisk at system startup.";
			ChangeServiceConfig2(h_svc, SERVICE_CONFIG_DESCRIPTION, &svc_description);
		} else
			MessageBox(NULL, t[MSG_24], L"AIM Toolkit", MB_ICONERROR);
	}

	h_ShellHWDetection = OpenService(h_scman, L"ShellHWDetection", SERVICE_QUERY_CONFIG | SERVICE_CHANGE_CONFIG | SERVICE_QUERY_STATUS | SERVICE_START | SERVICE_STOP);
	QueryServiceStatus(h_ShellHWDetection, &ss_ShellHWDetection);
	if (ss_ShellHWDetection.dwCurrentState == SERVICE_RUNNING)
		ControlService(h_ShellHWDetection, SERVICE_CONTROL_STOP, &ss);
	sn_ShellHWDetection.pfnNotifyCallback = ShellHWDetection_callback;
	NotifyServiceStatusChange(h_ShellHWDetection, SERVICE_NOTIFY_RUNNING, &sn_ShellHWDetection);

	RtlGetVersion(&os_ver);
	if ((os_ver.dwMajorVersion == 10 && !os_ver.dwMinorVersion && os_ver.dwBuildNumber < 18323) || !GetLargePageMinimum()) large_page_support_ok = FALSE;

	// set up the property sheet
	ZeroMemory(psp, sizeof psp);

	psp[0].dwSize = sizeof(PROPSHEETPAGE);
	psp[0].dwFlags = PSP_USETITLE | PSP_PREMATURE;
	psp[0].hInstance = hinst;
	psp[0].pszTemplate = L"TAB1";
	psp[0].pfnDlgProc = Tab1Proc;
	psp[0].pszTitle = t[TAB1_0] ? t[TAB1_0] : L"Basic";

	psp[1].dwSize = sizeof(PROPSHEETPAGE);
	psp[1].dwFlags = PSP_USETITLE | PSP_PREMATURE;
	psp[1].hInstance = hinst;
	psp[1].pszTemplate = L"TAB2";
	psp[1].pfnDlgProc = Tab2Proc;
	psp[1].pszTitle = t[TAB2_0] ? t[TAB2_0] : L"Advanced";

	psp[2].dwSize = sizeof(PROPSHEETPAGE);
	psp[2].dwFlags = PSP_USETITLE | PSP_PREMATURE;
	psp[2].hInstance = hinst;
	psp[2].pszTemplate = L"TAB3";
	psp[2].pfnDlgProc = Tab3Proc;
	psp[2].pszTitle = t[TAB3_0] ? t[TAB3_0] : L"Data";

	psp[3].dwSize = sizeof(PROPSHEETPAGE);
	psp[3].dwFlags = PSP_USETITLE | PSP_PREMATURE;
	psp[3].hInstance = hinst;
	psp[3].pszTemplate = L"TAB4";
	psp[3].pfnDlgProc = Tab4Proc;
	psp[3].pszTitle = L"Monitoring";

	psh.dwFlags = PSH_NOAPPLYNOW | PSH_PROPSHEETPAGE | PSH_NOCONTEXTHELP | PSH_USEHICON;
	psh.hIcon = hIcon;
	psh.pszCaption = L"AIM Toolkit";
	psh.nPages = 4;
	psh.ppsp = (LPCPROPSHEETPAGE)&psp;

	// initialize tooltips
	hTTip = CreateWindow(TOOLTIPS_CLASS, NULL, TTS_ALWAYSTIP | TTS_NOPREFIX, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, NULL, NULL, hinst, NULL); 
	SendMessage(hTTip, TTM_SETMAXTIPWIDTH, 0, 1000);
	SendMessage(hTTip, TTM_SETDELAYTIME, TTDT_AUTOPOP, 20000);

	PropertySheet(&psh);

	configure_services_and_exit();
}
