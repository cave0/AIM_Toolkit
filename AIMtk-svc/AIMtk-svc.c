#include <windows.h>
#include <wtsapi32.h>
#include <winternl.h>
#include <ntstatus.h>
#include <intrin.h>
#pragma GCC diagnostic ignored "-Wunknown-pragmas"
#include "..\inc\common.h"

static ULONGLONG (WINAPI *ImScsiSetAPIFlags)(ULONGLONG);
static BOOL (WINAPI *ImScsiCreateDevice)(HWND, HANDLE, PDEVICE_NUMBER, PLARGE_INTEGER, LPDWORD, PLARGE_INTEGER, LPDWORD, LPCWSTR, BOOL, LPWSTR, BOOL);
static BOOL (WINAPI *ImScsiRemoveDeviceByMountPoint)(HWND, LPCWSTR);

#define DEF_BUFFER_SIZE (1 << 20)
#define SYNC_MODE_SHUTDOWN 1
#define SYNC_MODE_MANUAL 2
#define SYNC_MODE_PERIODIC 3
#define SYNC_MODE_SLEEP 4
#define SYNC_SLEEP_FLAG 0x10
#define SYNC_SLEEP_BUDGET_MS 1200
#define SYNC_STATUS_RUNNING 1
#define SYNC_STATUS_SUCCESS 2
#define SYNC_STATUS_FAILED 3
#define PERIODIC_CHECK_MS 60000

static HANDLE stop_event = NULL;
static HANDLE sleep_sync_request_event = NULL;
static SERVICE_STATUS_HANDLE SvcStatusHandle = NULL;
static SERVICE_STATUS SvcStatus = {SERVICE_WIN32_OWN_PROCESS, SERVICE_STOPPED, 0, NO_ERROR, 0, 0, 0};
static DWORD svc_main_exit_code = ERROR_SUCCESS;
static volatile LONG shutdown_sync_exit_code = ERROR_SUCCESS;

static WCHAR *path_source, *path_dest, *base_source, *base_dest;
#define SYNC_EXCLUDED_MAX_CHARS 500
#define SYNC_EXCLUDED_MAX_ENTRIES (SYNC_EXCLUDED_MAX_CHARS / 2 + 1)
static WCHAR *excluded_list[SYNC_EXCLUDED_MAX_ENTRIES] = {};
static DWORD flags;
static void *buf;
static ULONGLONG sync_files_copied, sync_bytes_copied, sync_files_deleted;
static DWORD sync_first_error, sync_error_count;
static BOOL sync_any_error;
static volatile LONG shutdown_started;
static CRITICAL_SECTION service_status_lock;
static BOOL service_status_lock_initialized;
static volatile LONG service_stop_pending;
static ULONGLONG service_status_last_checkpoint_tick;
static BOOL sync_stop_reported;
static ULONGLONG sync_deadline_tick;
static BOOL sync_deadline_reported;

static void set_sync_error(DWORD error)
{
	if (!error) error = ERROR_GEN_FAILURE;
	if (!sync_first_error) sync_first_error = error;
	sync_error_count++;
	sync_any_error = TRUE;
}

static BOOL sync_deadline_expired(void)
{
	if (!sync_deadline_tick || GetTickCount64() < sync_deadline_tick) return FALSE;
	if (!sync_deadline_reported) {
		sync_deadline_reported = TRUE;
		set_sync_error(ERROR_TIMEOUT);
	}
	return TRUE;
}


#define SERVICE_STOP_WAIT_HINT_MS 30000
#define SERVICE_SHUTDOWN_WAIT_HINT_MS 60000
#define SERVICE_STATUS_CHECKPOINT_INTERVAL_MS 2000

static BOOL sync_abort_requested(void)
{
	if (stop_event && WaitForSingleObject(stop_event, 0) == WAIT_OBJECT_0) {
		if (!sync_stop_reported) {
			sync_stop_reported = TRUE;
			set_sync_error(ERROR_OPERATION_ABORTED);
		}
		return TRUE;
	}
	return sync_deadline_expired();
}

static void service_begin_stop_pending(DWORD wait_hint)
{
	if (!SvcStatusHandle || !service_status_lock_initialized) return;
	EnterCriticalSection(&service_status_lock);
	if (SvcStatus.dwCurrentState != SERVICE_STOPPED &&
		SvcStatus.dwCurrentState != SERVICE_STOP_PENDING) {
		SvcStatus.dwCurrentState = SERVICE_STOP_PENDING;
		SvcStatus.dwControlsAccepted = 0;
		SvcStatus.dwWin32ExitCode = NO_ERROR;
		SvcStatus.dwCheckPoint = 1;
		SvcStatus.dwWaitHint = wait_hint ? wait_hint : SERVICE_STOP_WAIT_HINT_MS;
		service_status_last_checkpoint_tick = GetTickCount64();
		InterlockedExchange(&service_stop_pending, 1);
		SetServiceStatus(SvcStatusHandle, &SvcStatus);
	}
	LeaveCriticalSection(&service_status_lock);
}

static void service_update_stop_progress(void)
{
	ULONGLONG now;
	if (!SvcStatusHandle ||
		!InterlockedCompareExchange(&service_stop_pending, 0, 0) ||
		!service_status_lock_initialized)
		return;
	now = GetTickCount64();
	EnterCriticalSection(&service_status_lock);
	if (SvcStatus.dwCurrentState == SERVICE_STOP_PENDING &&
		now - service_status_last_checkpoint_tick >= SERVICE_STATUS_CHECKPOINT_INTERVAL_MS) {
		SvcStatus.dwCheckPoint++;
		SvcStatus.dwWaitHint = SERVICE_STOP_WAIT_HINT_MS;
		service_status_last_checkpoint_tick = now;
		SetServiceStatus(SvcStatusHandle, &SvcStatus);
	}
	LeaveCriticalSection(&service_status_lock);
}

static void make_disk_value_name(WCHAR *value_name, size_t value_name_count,
	WCHAR disk_key, DWORD wanted_drive, LPCWSTR value_suffix)
{
	if (disk_key == wanted_drive && disk_key >= L'A' && disk_key <= L'Z')
		lstrcpynW(value_name, value_suffix, (int)value_name_count);
	else {
		value_name[0] = disk_key;
		value_name[1] = L'_';
		lstrcpynW(value_name + 2, value_suffix, (int)value_name_count - 2);
	}
}

static LONG set_disk_value(HKEY key, WCHAR disk_key, DWORD wanted_drive, LPCWSTR value_suffix,
	DWORD value_type, const void *value_data, DWORD value_size)
{
	WCHAR value_name[64];
	make_disk_value_name(value_name, _countof(value_name), disk_key, wanted_drive, value_suffix);
	return RegSetValueExW(key, value_name, 0, value_type, (const BYTE*)value_data, value_size);
}

static LONG set_disk_dword(HKEY key, WCHAR disk_key, DWORD wanted_drive, LPCWSTR suffix, DWORD value)
{
	return set_disk_value(key, disk_key, wanted_drive, suffix, REG_DWORD, &value, sizeof value);
}

static LONG read_profile_dword(HKEY key, LPCWSTR value_name, DWORD *value_out)
{
	DWORD candidate = 0, type = 0, size = sizeof candidate;
	LONG result;

	if (!key || !value_name || !value_out)
		return ERROR_INVALID_PARAMETER;
	result = RegQueryValueExW(key, value_name, NULL, &type, (BYTE*)&candidate, &size);
	if (result != ERROR_SUCCESS)
		return result;
	if (type != REG_DWORD || size != sizeof candidate)
		return ERROR_INVALID_DATA;
	*value_out = candidate;
	return ERROR_SUCCESS;
}

static LONG read_optional_profile_dword(HKEY key, LPCWSTR value_name,
	DWORD default_value, DWORD *value_out)
{
	DWORD candidate;
	LONG result;

	if (!value_out)
		return ERROR_INVALID_PARAMETER;
	*value_out = default_value;
	result = read_profile_dword(key, value_name, &candidate);
	if (result == ERROR_FILE_NOT_FOUND)
		return ERROR_SUCCESS;
	if (result != ERROR_SUCCESS)
		return result;
	*value_out = candidate;
	return ERROR_SUCCESS;
}

static LONG read_profile_qword(HKEY key, LPCWSTR value_name, ULONGLONG *value_out)
{
	ULONGLONG candidate = 0;
	DWORD type = 0, size = sizeof candidate;
	LONG result;

	if (!key || !value_name || !value_out)
		return ERROR_INVALID_PARAMETER;
	result = RegQueryValueExW(key, value_name, NULL, &type, (BYTE*)&candidate, &size);
	if (result != ERROR_SUCCESS)
		return result;
	if (type != REG_QWORD || size != sizeof candidate)
		return ERROR_INVALID_DATA;
	*value_out = candidate;
	return ERROR_SUCCESS;
}

static LONG read_optional_profile_qword(HKEY key, LPCWSTR value_name,
	ULONGLONG default_value, ULONGLONG *value_out)
{
	ULONGLONG candidate;
	LONG result;

	if (!value_out)
		return ERROR_INVALID_PARAMETER;
	*value_out = default_value;
	result = read_profile_qword(key, value_name, &candidate);
	if (result == ERROR_FILE_NOT_FOUND)
		return ERROR_SUCCESS;
	if (result != ERROR_SUCCESS)
		return result;
	*value_out = candidate;
	return ERROR_SUCCESS;
}

static LONG read_wanted_drive(HKEY key, DWORD *wanted_drive_out)
{
	DWORD wanted_drive;
	LONG result;

	if (!wanted_drive_out)
		return ERROR_INVALID_PARAMETER;
	result = read_optional_profile_dword(key, L"WantedDrive", 'R', &wanted_drive);
	if (result != ERROR_SUCCESS)
		return result;
	if (wanted_drive < 'A' || wanted_drive > 'Z')
		return ERROR_INVALID_DATA;
	*wanted_drive_out = wanted_drive;
	return ERROR_SUCCESS;
}


static LONG read_profile_reg_sz(HKEY key, LPCWSTR value_name,
	LPWSTR value_out, SIZE_T cch_value_out)
{
	DWORD type = 0, bytes;
	SIZE_T chars;
	LONG result;

	if (!key || !value_name || !value_out || !cch_value_out ||
		cch_value_out > MAXDWORD / sizeof(WCHAR))
		return ERROR_INVALID_PARAMETER;
	value_out[0] = 0;
	bytes = (DWORD)(cch_value_out * sizeof(WCHAR));
	result = RegQueryValueExW(key, value_name, NULL, &type, (BYTE*)value_out, &bytes);
	if (result != ERROR_SUCCESS)
		return result;
	if (type != REG_SZ || bytes < sizeof(WCHAR) ||
		bytes > cch_value_out * sizeof(WCHAR) || bytes % sizeof(WCHAR))
		return ERROR_INVALID_DATA;
	chars = bytes / sizeof(WCHAR);
	if (value_out[chars - 1] != 0 || lstrlenW(value_out) != chars - 1)
		return ERROR_INVALID_DATA;
	return ERROR_SUCCESS;
}

static LONG set_disk_qword(HKEY key, WCHAR disk_key, DWORD wanted_drive, LPCWSTR suffix, ULONGLONG value)
{
	return set_disk_value(key, disk_key, wanted_drive, suffix, REG_QWORD, &value, sizeof value);
}

static BOOL read_disk_sync_generation(HKEY key, WCHAR disk_key, DWORD wanted_drive,
	DWORD *generation, DWORD *error_out)
{
	WCHAR value_name[64];
	DWORD type = 0, size = sizeof(*generation);
	LONG error;
	if (!generation) {
		if (error_out) *error_out = ERROR_INVALID_PARAMETER;
		return FALSE;
	}
	make_disk_value_name(value_name, _countof(value_name), disk_key, wanted_drive, L"SyncGeneration");
	*generation = 0;
	error = RegQueryValueExW(key, value_name, NULL, &type, (BYTE*)generation, &size);
	if (error == ERROR_FILE_NOT_FOUND)
		return TRUE;
	if (error != ERROR_SUCCESS || type != REG_DWORD || size != sizeof(*generation)) {
		if (error_out) *error_out = error == ERROR_SUCCESS ? ERROR_INVALID_DATA : (DWORD)error;
		return FALSE;
	}
	return TRUE;
}

/* Must be called while holding Global\\AIMtkSyncMutex. */
static BOOL begin_disk_sync_status_update(HKEY key, WCHAR disk_key, DWORD wanted_drive,
	DWORD *odd_generation, DWORD *error_out)
{
	DWORD generation = 0, error = ERROR_SUCCESS;
	if (!read_disk_sync_generation(key, disk_key, wanted_drive, &generation, &error)) {
		if (error_out) *error_out = error;
		return FALSE;
	}
	if (generation & 1) generation++;
	generation++;
	error = (DWORD)set_disk_dword(key, disk_key, wanted_drive, L"SyncGeneration", generation);
	if (error != ERROR_SUCCESS) {
		if (error_out) *error_out = error;
		return FALSE;
	}
	if (odd_generation) *odd_generation = generation;
	return TRUE;
}

static BOOL end_disk_sync_status_update(HKEY key, WCHAR disk_key, DWORD wanted_drive,
	DWORD odd_generation, DWORD *error_out)
{
	LONG error = set_disk_dword(key, disk_key, wanted_drive, L"SyncGeneration", odd_generation + 1);
	if (error != ERROR_SUCCESS) {
		if (error_out) *error_out = (DWORD)error;
		return FALSE;
	}
	return TRUE;
}

static void append_hex8(WCHAR *destination, DWORD value)
{
	static const WCHAR digits[] = L"0123456789ABCDEF";
	int i;
	for (i = 7; i >= 0; i--) {
		destination[i] = digits[value & 0xf];
		value >>= 4;
	}
}

static ULONGLONG get_filetime_value(const FILETIME *ft)
{
	ULARGE_INTEGER value;
	value.LowPart = ft->dwLowDateTime;
	value.HighPart = ft->dwHighDateTime;
	return value.QuadPart;
}

static BOOL write_disk_sync_running_status(HKEY key, WCHAR disk_key, DWORD wanted_drive,
	DWORD previous_status, ULONGLONG started)
{
	DWORD generation, error = ERROR_SUCCESS;
	if (!begin_disk_sync_status_update(key, disk_key, wanted_drive, &generation, &error))
		return FALSE;
	if (set_disk_dword(key, disk_key, wanted_drive, L"SyncInterrupted",
		previous_status == SYNC_STATUS_RUNNING) != ERROR_SUCCESS ||
		set_disk_qword(key, disk_key, wanted_drive, L"SyncLastAttempt", started) != ERROR_SUCCESS ||
		set_disk_qword(key, disk_key, wanted_drive, L"SyncLastDurationMs", 0) != ERROR_SUCCESS ||
		set_disk_qword(key, disk_key, wanted_drive, L"SyncFilesCopied", 0) != ERROR_SUCCESS ||
		set_disk_qword(key, disk_key, wanted_drive, L"SyncBytesCopied", 0) != ERROR_SUCCESS ||
		set_disk_qword(key, disk_key, wanted_drive, L"SyncFilesDeleted", 0) != ERROR_SUCCESS ||
		set_disk_dword(key, disk_key, wanted_drive, L"SyncErrorCount", 0) != ERROR_SUCCESS ||
		set_disk_dword(key, disk_key, wanted_drive, L"SyncLastError", ERROR_SUCCESS) != ERROR_SUCCESS ||
		set_disk_dword(key, disk_key, wanted_drive, L"SyncStatus", SYNC_STATUS_RUNNING) != ERROR_SUCCESS)
		return FALSE; /* Leave the generation odd so readers reject a partial update. */
	return end_disk_sync_status_update(key, disk_key, wanted_drive, generation, &error);
}

static BOOL write_disk_sync_status(HKEY key, WCHAR disk_key, DWORD wanted_drive,
	DWORD status, DWORD error_code, ULONGLONG started, ULONGLONG duration_ms)
{
	DWORD generation, error = ERROR_SUCCESS;
	FILETIME now;
	if (!begin_disk_sync_status_update(key, disk_key, wanted_drive, &generation, &error))
		return FALSE;
	GetSystemTimeAsFileTime(&now);
	if (set_disk_qword(key, disk_key, wanted_drive, L"SyncLastAttempt", started) != ERROR_SUCCESS ||
		set_disk_qword(key, disk_key, wanted_drive, L"SyncLastDurationMs", duration_ms) != ERROR_SUCCESS ||
		set_disk_qword(key, disk_key, wanted_drive, L"SyncFilesCopied", sync_files_copied) != ERROR_SUCCESS ||
		set_disk_qword(key, disk_key, wanted_drive, L"SyncBytesCopied", sync_bytes_copied) != ERROR_SUCCESS ||
		set_disk_qword(key, disk_key, wanted_drive, L"SyncFilesDeleted", sync_files_deleted) != ERROR_SUCCESS ||
		set_disk_dword(key, disk_key, wanted_drive, L"SyncErrorCount", sync_error_count) != ERROR_SUCCESS ||
		set_disk_dword(key, disk_key, wanted_drive, L"SyncLastError", error_code) != ERROR_SUCCESS)
		return FALSE;
	if (status == SYNC_STATUS_SUCCESS &&
		set_disk_qword(key, disk_key, wanted_drive, L"SyncLastSuccess", get_filetime_value(&now)) != ERROR_SUCCESS)
		return FALSE;
	if (set_disk_dword(key, disk_key, wanted_drive, L"SyncStatus", status) != ERROR_SUCCESS)
		return FALSE;
	return end_disk_sync_status_update(key, disk_key, wanted_drive, generation, &error);
}

static BOOL recover_disk_sync_status(HKEY key, WCHAR disk_key, DWORD wanted_drive)
{
	DWORD generation, error = ERROR_SUCCESS;
	if (!begin_disk_sync_status_update(key, disk_key, wanted_drive, &generation, &error))
		return FALSE;
	if (set_disk_dword(key, disk_key, wanted_drive, L"SyncInterrupted", 1) != ERROR_SUCCESS ||
		set_disk_dword(key, disk_key, wanted_drive, L"SyncStatus", SYNC_STATUS_FAILED) != ERROR_SUCCESS ||
		set_disk_dword(key, disk_key, wanted_drive, L"SyncErrorCount", 1) != ERROR_SUCCESS ||
		set_disk_dword(key, disk_key, wanted_drive, L"SyncLastError", ERROR_PROCESS_ABORTED) != ERROR_SUCCESS)
		return FALSE;
	return end_disk_sync_status_update(key, disk_key, wanted_drive, generation, &error);
}


static BOOL load_sync_excluded_list(HKEY key, LPCWSTR value_name, LPWSTR buffer,
	SIZE_T cch_buffer, DWORD *error_out)
{
	DWORD type = 0, bytes;
	SIZE_T chars;
	LONG result;

	if (error_out) *error_out = ERROR_SUCCESS;
	if (!key || !value_name || !buffer || cch_buffer < 2 ||
		cch_buffer > MAXDWORD / sizeof(WCHAR)) {
		if (error_out) *error_out = ERROR_INVALID_PARAMETER;
		return FALSE;
	}
	buffer[0] = 0;
	bytes = (DWORD)(cch_buffer * sizeof(WCHAR));
	result = RegQueryValueExW(key, value_name, NULL, &type, (BYTE*)buffer, &bytes);
	if (result == ERROR_FILE_NOT_FOUND)
		return TRUE;
	if (result != ERROR_SUCCESS) {
		if (error_out) *error_out = (DWORD)result;
		return FALSE;
	}
	if (type != REG_SZ || bytes < sizeof(WCHAR) ||
		bytes > cch_buffer * sizeof(WCHAR) || bytes % sizeof(WCHAR)) {
		if (error_out) *error_out = ERROR_INVALID_DATA;
		return FALSE;
	}
	chars = bytes / sizeof(WCHAR);
	if (buffer[chars - 1] != 0 || lstrlenW(buffer) != chars - 1) {
		if (error_out) *error_out = ERROR_INVALID_DATA;
		return FALSE;
	}
	return TRUE;
}

/* SyncExcluded accepts CRLF, LF, or CR separators from REG_SZ/CLI imports. */
static BOOL parse_sync_excluded_list(LPWSTR buffer, DWORD *error_out)
{
	WCHAR *cursor;
	DWORD count = 0;

	if (error_out) *error_out = ERROR_SUCCESS;
	ZeroMemory(excluded_list, sizeof excluded_list);
	if (!buffer) {
		if (error_out) *error_out = ERROR_INVALID_PARAMETER;
		return FALSE;
	}
	cursor = buffer;
	while (*cursor) {
		WCHAR *line_start = cursor;
		while (*cursor && *cursor != L'\r' && *cursor != L'\n')
			++cursor;
		if (cursor > line_start) {
			if (count >= _countof(excluded_list) - 1) {
				ZeroMemory(excluded_list, sizeof excluded_list);
				if (error_out) *error_out = ERROR_INVALID_DATA;
				return FALSE;
			}
			excluded_list[count++] = line_start;
		}
		if (*cursor == L'\r') {
			*cursor++ = 0;
			if (*cursor == L'\n') ++cursor;
		} else if (*cursor == L'\n') {
			*cursor++ = 0;
		}
	}
	return TRUE;
}

static BOOL copy_file(BOOL is_directory)
{
	DWORD bytes_read = 0, bytes_written = 0, dest_attrib, source_access;
	void *read_context = NULL, *write_context = NULL;
	FILE_BASIC_INFORMATION source_basic, current_basic;
	IO_STATUS_BLOCK iosb;
	LARGE_INTEGER source_size;
	ULONGLONG file_bytes_copied = 0;
	WCHAR temp_path[32768];
	HANDLE source_handle = INVALID_HANDLE_VALUE, dest_handle = INVALID_HANDLE_VALUE;
	BOOL source_basic_ok = FALSE, success = FALSE, temp_created = FALSE;
	BOOL dest_attr_changed = FALSE, error_reported = FALSE;
	DWORD error = ERROR_SUCCESS;
	int attempt, parent_length;
	WCHAR *last_slash;

	if (sync_abort_requested()) return FALSE;
	source_access = GENERIC_READ | ACCESS_SYSTEM_SECURITY;
	if (!is_directory && (flags & 2)) source_access |= FILE_WRITE_ATTRIBUTES;
	source_handle = CreateFileW(path_source, source_access,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
		FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
	if (source_handle == INVALID_HANDLE_VALUE) {
		set_sync_error(GetLastError());
		return FALSE;
	}

	source_basic_ok = NtQueryInformationFile(source_handle, &iosb, &source_basic,
		sizeof source_basic, FileBasicInformation) == STATUS_SUCCESS;
	if (!source_basic_ok) {
		error = ERROR_GEN_FAILURE;
		goto cleanup;
	}
	if (!is_directory) {
		if (!GetFileSizeEx(source_handle, &source_size)) {
			error = GetLastError();
			goto cleanup;
		}
	}

	dest_attrib = GetFileAttributesW(path_dest);
	if (is_directory) {
		dest_handle = CreateFileW(path_dest,
			GENERIC_WRITE | WRITE_OWNER | WRITE_DAC | ACCESS_SYSTEM_SECURITY,
			FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
			FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
	} else {
		last_slash = path_dest;
		while (*last_slash) last_slash++;
		while (last_slash > path_dest && last_slash[-1] != L'\\') last_slash--;
		if (last_slash == path_dest) {
			error = ERROR_INVALID_NAME;
			goto cleanup;
		}
		parent_length = (int)(last_slash - path_dest);
		if (parent_length + 34 >= (int)_countof(temp_path)) {
			error = ERROR_FILENAME_EXCED_RANGE;
			goto cleanup;
		}
		memcpy(temp_path, path_dest, parent_length * sizeof(WCHAR));
		for (attempt = 0; attempt < 16; attempt++) {
			WCHAR *temp_name = temp_path + parent_length;
			memcpy(temp_name, L".~aimtk-sync-", 13 * sizeof(WCHAR));
			append_hex8(temp_name + 13, GetCurrentProcessId());
			temp_name[21] = L'-';
			append_hex8(temp_name + 22, GetTickCount() + attempt);
			lstrcpyW(temp_name + 30, L".tmp");
			dest_handle = CreateFileW(temp_path,
				GENERIC_WRITE | WRITE_OWNER | WRITE_DAC | ACCESS_SYSTEM_SECURITY,
				0, NULL, CREATE_NEW,
				FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
			if (dest_handle != INVALID_HANDLE_VALUE) {
				temp_created = TRUE;
				break;
			}
			if (GetLastError() != ERROR_FILE_EXISTS && GetLastError() != ERROR_ALREADY_EXISTS)
				break;
		}
	}
	if (dest_handle == INVALID_HANDLE_VALUE) {
		error = GetLastError();
		goto cleanup;
	}

	do {
		if (sync_abort_requested()) {
			error = sync_stop_reported ? ERROR_OPERATION_ABORTED : ERROR_TIMEOUT;
			error_reported = TRUE;
			break;
		}
		if (!BackupRead(source_handle, buf, DEF_BUFFER_SIZE, &bytes_read, FALSE, TRUE, &read_context)) {
			error = GetLastError();
			break;
		}
		if (!bytes_read) {
			success = TRUE;
			break;
		}
		if (sync_abort_requested()) {
			error = sync_stop_reported ? ERROR_OPERATION_ABORTED : ERROR_TIMEOUT;
			error_reported = TRUE;
			break;
		}
		if (!BackupWrite(dest_handle, buf, bytes_read, &bytes_written, FALSE, TRUE, &write_context)) {
			error = GetLastError();
			break;
		}
		if (bytes_written != bytes_read) {
			error = ERROR_WRITE_FAULT;
			break;
		}
		file_bytes_copied += bytes_written;
		service_update_stop_progress();
	} while (TRUE);

	if (read_context && !BackupRead(source_handle, NULL, 0, NULL, TRUE, FALSE, &read_context)) {
		if (success) error = GetLastError();
		success = FALSE;
	}
	if (write_context && !BackupWrite(dest_handle, NULL, 0, NULL, TRUE, FALSE, &write_context)) {
		if (success) error = GetLastError();
		success = FALSE;
	}

	/* Do not replace a good destination with a file that changed while being read. */
	if (success && !is_directory) {
		LARGE_INTEGER current_size;
		if (NtQueryInformationFile(source_handle, &iosb, &current_basic,
			sizeof current_basic, FileBasicInformation) != STATUS_SUCCESS ||
			!GetFileSizeEx(source_handle, &current_size) ||
			current_size.QuadPart != source_size.QuadPart ||
			current_basic.LastWriteTime.QuadPart != source_basic.LastWriteTime.QuadPart ||
			current_basic.ChangeTime.QuadPart != source_basic.ChangeTime.QuadPart) {
			error = ERROR_RETRY;
			success = FALSE;
		}
	}
	if (success && sync_abort_requested()) {
		error = sync_stop_reported ? ERROR_OPERATION_ABORTED : ERROR_TIMEOUT;
		success = FALSE;
		error_reported = TRUE;
	}
	if (success && source_basic_ok &&
		NtSetInformationFile(dest_handle, &iosb, &source_basic, sizeof source_basic,
			FileBasicInformation) != STATUS_SUCCESS) {
		error = ERROR_GEN_FAILURE;
		success = FALSE;
	}
	if (success && !is_directory && !FlushFileBuffers(dest_handle)) {
		error = GetLastError();
		success = FALSE;
	}
	if (success && sync_abort_requested()) {
		error = sync_stop_reported ? ERROR_OPERATION_ABORTED : ERROR_TIMEOUT;
		success = FALSE;
		error_reported = TRUE;
	}

	CloseHandle(dest_handle);
	dest_handle = INVALID_HANDLE_VALUE;

	if (success && !is_directory) {
		if (dest_attrib != INVALID_FILE_ATTRIBUTES && (dest_attrib & FILE_ATTRIBUTE_READONLY)) {
			if (!SetFileAttributesW(path_dest, dest_attrib & ~FILE_ATTRIBUTE_READONLY)) {
				error = GetLastError();
				success = FALSE;
			} else dest_attr_changed = TRUE;
		}
		if (success && !MoveFileExW(temp_path, path_dest, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
			error = GetLastError();
			success = FALSE;
		}
		if (success) temp_created = FALSE;
		else if (dest_attr_changed) SetFileAttributesW(path_dest, dest_attrib);
	}

	if (success) {
		if (!is_directory) {
			sync_files_copied++;
			sync_bytes_copied += file_bytes_copied;
		}
		service_update_stop_progress();

		/* Clear Archive only after a successful copy and only when the source
		   timestamps did not change while it was being copied. */
		if (!is_directory && (flags & 2) && source_basic_ok &&
			(source_basic.FileAttributes & FILE_ATTRIBUTE_ARCHIVE)) {
			LARGE_INTEGER current_size;
			if (NtQueryInformationFile(source_handle, &iosb, &current_basic,
				sizeof current_basic, FileBasicInformation) != STATUS_SUCCESS ||
				!GetFileSizeEx(source_handle, &current_size)) {
				set_sync_error(ERROR_GEN_FAILURE);
			} else if (current_size.QuadPart != source_size.QuadPart ||
				current_basic.LastWriteTime.QuadPart != source_basic.LastWriteTime.QuadPart ||
				current_basic.ChangeTime.QuadPart != source_basic.ChangeTime.QuadPart) {
				/* The file changed during the copy. Keep its Archive bit set so a
				   later pass retries it, and do not report a clean synchronization. */
				set_sync_error(ERROR_RETRY);
			} else if (current_basic.FileAttributes & FILE_ATTRIBUTE_ARCHIVE) {
				current_basic.FileAttributes &= ~FILE_ATTRIBUTE_ARCHIVE;
				if (NtSetInformationFile(source_handle, &iosb, &current_basic,
					sizeof current_basic, FileBasicInformation) != STATUS_SUCCESS)
					set_sync_error(ERROR_ACCESS_DENIED);
			}
		}
	} else if (!error_reported) {
		set_sync_error(error ? error : ERROR_GEN_FAILURE);
		error_reported = TRUE;
	}

cleanup:
	if (dest_handle != INVALID_HANDLE_VALUE) CloseHandle(dest_handle);
	if (temp_created) {
		SetFileAttributesW(temp_path, FILE_ATTRIBUTE_NORMAL);
		if (!DeleteFileW(temp_path) && GetLastError() != ERROR_FILE_NOT_FOUND)
			set_sync_error(GetLastError());
	}
	if (dest_attr_changed && !success && !SetFileAttributesW(path_dest, dest_attrib))
		set_sync_error(GetLastError());
	if (source_handle != INVALID_HANDLE_VALUE) CloseHandle(source_handle);
	if (error && !error_reported) set_sync_error(error);
	return success;
}

static void scan_dir_copy(int index_source, int index_dest)
{
	WIN32_FIND_DATA entry;
	HANDLE fff;
	DWORD attrib, error;
	int name_size, i;

	if (sync_abort_requested()) return;
	*(ULONG*)(path_source + index_source) = '*';
	if ((fff = FindFirstFileW(path_source, &entry)) == INVALID_HANDLE_VALUE) {
		error = GetLastError();
		if (error != ERROR_FILE_NOT_FOUND && error != ERROR_NO_MORE_FILES)
			set_sync_error(error);
		return;
	}
	do {
		if (sync_abort_requested()) break;
		service_update_stop_progress();
		name_size = lstrlenW(entry.cFileName) + 1;
		if (index_source + name_size > 32765 || index_dest + name_size > 32765) {
			set_sync_error(ERROR_FILENAME_EXCED_RANGE);
			continue;
		}
		memcpy(&path_source[index_source], entry.cFileName, name_size * sizeof(WCHAR));
		memcpy(&path_dest[index_dest], entry.cFileName, name_size * sizeof(WCHAR));
		if (entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
			if (entry.cFileName[0] == '.' && (!entry.cFileName[1] ||
				(entry.cFileName[1] == '.' && !entry.cFileName[2]))) continue;
			i = 0;
			while (excluded_list[i] && lstrcmpiW(base_source, excluded_list[i])) i++;
			if (excluded_list[i]) continue;

			attrib = GetFileAttributesW(path_dest);
			if (attrib == INVALID_FILE_ATTRIBUTES) {
				error = GetLastError();
				if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) {
					/* Unknown destination state must not authorize recursive traversal. */
					set_sync_error(error);
					continue;
				}
			}
			if (attrib != INVALID_FILE_ATTRIBUTES && (attrib & FILE_ATTRIBUTE_DIRECTORY)) {
				if (entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
					if (!RemoveDirectoryW(path_dest) && GetLastError() != ERROR_PATH_NOT_FOUND &&
						GetLastError() != ERROR_FILE_NOT_FOUND)
						set_sync_error(GetLastError());
					if (!CreateDirectoryW(path_dest, NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
						set_sync_error(GetLastError());
					else copy_file(TRUE);
				} else if (attrib & FILE_ATTRIBUTE_REPARSE_POINT) {
					/* Never recurse through a destination junction/symlink when the
					   matching source entry is an ordinary directory. */
					set_sync_error(ERROR_CANT_ACCESS_FILE);
					continue;
				}
			} else {
				if (attrib != INVALID_FILE_ATTRIBUTES) {
					if ((attrib & FILE_ATTRIBUTE_READONLY) &&
						!SetFileAttributesW(path_dest, FILE_ATTRIBUTE_NORMAL))
						set_sync_error(GetLastError());
					if (!DeleteFileW(path_dest) && GetLastError() != ERROR_FILE_NOT_FOUND)
						set_sync_error(GetLastError());
				}
				if (!CreateDirectoryW(path_dest, NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
					set_sync_error(GetLastError());
				else copy_file(TRUE);
			}

			if (entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
			*(ULONG*)(path_source + index_source + name_size - 1) = '\\';
			*(ULONG*)(path_dest + index_dest + name_size - 1) = '\\';
			scan_dir_copy(index_source + name_size, index_dest + name_size);
		} else if (!(flags & 2) || (entry.dwFileAttributes & FILE_ATTRIBUTE_ARCHIVE)) {
			copy_file(FALSE);
		}
	} while (FindNextFileW(fff, &entry));
	{
		DWORD find_error = GetLastError();
		if (!sync_abort_requested() && find_error != ERROR_NO_MORE_FILES)
			set_sync_error(find_error);
	}
	FindClose(fff);
}

static void scan_dir_delete(int index_source, int index_dest, BOOL del_recurs)
{
	WIN32_FIND_DATA entry;
	HANDLE fff;
	DWORD source_attrib, source_error;
	BOOL source_exist;
	int name_size, i;

	if (sync_abort_requested()) return;
	*(ULONG*)(path_dest + index_dest) = '*';
	if ((fff = FindFirstFileW(path_dest, &entry)) == INVALID_HANDLE_VALUE) {
		DWORD error = GetLastError();
		if (error != ERROR_FILE_NOT_FOUND && error != ERROR_NO_MORE_FILES)
			set_sync_error(error);
		return;
	}
	do {
		if (sync_abort_requested()) break;
		service_update_stop_progress();
		name_size = lstrlenW(entry.cFileName) + 1;
		if (index_source + name_size > 32765 || index_dest + name_size > 32765) {
			set_sync_error(ERROR_FILENAME_EXCED_RANGE);
			continue;
		}
		memcpy(&path_source[index_source], entry.cFileName, name_size * sizeof(WCHAR));
		memcpy(&path_dest[index_dest], entry.cFileName, name_size * sizeof(WCHAR));
		source_attrib = GetFileAttributesW(path_source);
		source_error = source_attrib == INVALID_FILE_ATTRIBUTES ? GetLastError() : ERROR_SUCCESS;
		/* INVALID_FILE_ATTRIBUTES is 0xFFFFFFFF; never inspect its attribute
		   bits. A failed query is unknown state, not proof that the source
		   entry is missing or a reparse point. Preserve the destination entry. */
		if (source_attrib == INVALID_FILE_ATTRIBUTES && source_error != ERROR_PATH_NOT_FOUND &&
			source_error != ERROR_FILE_NOT_FOUND) {
			set_sync_error(source_error);
			continue;
		}
		source_exist = source_attrib != INVALID_FILE_ATTRIBUTES;
		if (entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
			if (entry.cFileName[0] == '.' && (!entry.cFileName[1] || (entry.cFileName[1] == '.' && !entry.cFileName[2]))) continue;
			i = 0;
			while (excluded_list[i] && lstrcmpiW(base_dest, excluded_list[i])) i++;
			if (excluded_list[i]) continue;
			if (!(entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
				*(ULONG*)(path_source + index_source + name_size - 1) = '\\';
				*(ULONG*)(path_dest + index_dest + name_size - 1) = '\\';
				scan_dir_delete(index_source + name_size, index_dest + name_size,
					del_recurs || (source_exist && (source_attrib & FILE_ATTRIBUTE_REPARSE_POINT)));
			}
			if (sync_abort_requested()) break;
			if (del_recurs || !source_exist || !(source_attrib & FILE_ATTRIBUTE_DIRECTORY) ||
				(!(source_attrib & FILE_ATTRIBUTE_REPARSE_POINT) && (entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))) {
				path_dest[index_dest + name_size - 1] = 0;
				if (sync_abort_requested()) break;
				if ((entry.dwFileAttributes & FILE_ATTRIBUTE_READONLY) && !SetFileAttributesW(path_dest, FILE_ATTRIBUTE_NORMAL))
					set_sync_error(GetLastError());
				if (sync_abort_requested()) break;
				if (RemoveDirectoryW(path_dest)) sync_files_deleted++;
				else if (GetLastError() != ERROR_PATH_NOT_FOUND && GetLastError() != ERROR_FILE_NOT_FOUND)
					set_sync_error(GetLastError());
			}
		}
		else if (del_recurs || !source_exist) {
			if (sync_abort_requested()) break;
			if ((entry.dwFileAttributes & FILE_ATTRIBUTE_READONLY) && !SetFileAttributesW(path_dest, FILE_ATTRIBUTE_NORMAL))
				set_sync_error(GetLastError());
			if (sync_abort_requested()) break;
			if (DeleteFileW(path_dest)) sync_files_deleted++;
			else if (GetLastError() != ERROR_PATH_NOT_FOUND && GetLastError() != ERROR_FILE_NOT_FOUND)
				set_sync_error(GetLastError());
		}
	} while (FindNextFileW(fff, &entry));
	{
		DWORD find_error = GetLastError();
		if (!sync_abort_requested() && find_error != ERROR_NO_MORE_FILES)
			set_sync_error(find_error);
	}
	FindClose(fff);
}

static DWORD __stdcall save_ramdisk(LPVOID lpParam)
{
	HMODULE h_aimapi = NULL;
	HKEY reg_key;
	DWORD wanted_drive = 'R', drive_mask, attrib, sync_interval, stored_status;
	DWORD reg_volume_id, volume_id, create_flags = IMSCSI_TYPE_FILE | IMSCSI_DEVICE_TYPE_HD;
	LONG value_result;
	DWORD mode = (DWORD)(ULONG_PTR)lpParam;
	BOOL dest_is_dir, mounted_image, disk_error;
	WCHAR key_name[64], temp_letter[4];
	WCHAR mount_point[MAX_PATH + 1], image_file[MAX_PATH + 1], *sync_excluded;
	HANDLE token = INVALID_HANDLE_VALUE, mutex = NULL;
	FILETIME now_ft;
	ULONGLONG last_success, start_tick, duration_ms;
	struct {DWORD PrivilegeCount; LUID_AND_ATTRIBUTES Privileges[3];} tok_priv;
	int i, j, processed_disks = 0;
	DWORD overall_error = ERROR_SUCCESS;

	if (!mode) mode = SYNC_MODE_MANUAL;
	mutex = CreateMutexW(NULL, FALSE, L"Global\\AIMtkSyncMutex");
	if (!mutex) {
		overall_error = GetLastError() ? GetLastError() : ERROR_GEN_FAILURE;
		
		return overall_error;
	}
	{
		DWORD wait_result;
		DWORD wait_ms = (mode == SYNC_MODE_PERIODIC || mode == SYNC_MODE_SHUTDOWN) ? 5000 : (mode == SYNC_MODE_SLEEP ? 0 : 60000);
		ULONGLONG wait_deadline = GetTickCount64() + 60ULL * 60 * 1000;
		do {
			wait_result = WaitForSingleObject(mutex, wait_ms);
			if (wait_result == WAIT_OBJECT_0 || wait_result == WAIT_ABANDONED) break;
			if (wait_result != WAIT_TIMEOUT || mode == SYNC_MODE_SLEEP ||
				(mode == SYNC_MODE_PERIODIC && stop_event && WaitForSingleObject(stop_event, 0) != WAIT_TIMEOUT)) {
				overall_error = wait_result == WAIT_TIMEOUT ? (mode == SYNC_MODE_SLEEP ? ERROR_BUSY : ERROR_OPERATION_ABORTED) : GetLastError();
				CloseHandle(mutex);
				
				return overall_error;
			}
			if (mode == SYNC_MODE_SHUTDOWN) service_update_stop_progress();
		} while (GetTickCount64() < wait_deadline);
		if (wait_result != WAIT_OBJECT_0 && wait_result != WAIT_ABANDONED) {
			CloseHandle(mutex);
			
			return ERROR_TIMEOUT;
		}
	}
	if (mode == SYNC_MODE_PERIODIC && stop_event && WaitForSingleObject(stop_event, 0) != WAIT_TIMEOUT) {
		ReleaseMutex(mutex);
		CloseHandle(mutex);
		return ERROR_SUCCESS;
	}

	sync_any_error = FALSE;
	sync_stop_reported = FALSE;
	sync_first_error = sync_error_count = 0;
	sync_files_copied = sync_bytes_copied = sync_files_deleted = 0;
	sync_deadline_tick = mode == SYNC_MODE_SLEEP ? GetTickCount64() + SYNC_SLEEP_BUDGET_MS : 0;
	sync_deadline_reported = FALSE;

	tok_priv.PrivilegeCount = 3;
	tok_priv.Privileges[0].Attributes = tok_priv.Privileges[1].Attributes =
		tok_priv.Privileges[2].Attributes = SE_PRIVILEGE_ENABLED;
	if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &token)) {
		overall_error = GetLastError();
		goto stop;
	}
	if (!LookupPrivilegeValueA(NULL, "SeBackupPrivilege", &tok_priv.Privileges[0].Luid) ||
		!LookupPrivilegeValueA(NULL, "SeRestorePrivilege", &tok_priv.Privileges[1].Luid) ||
		!LookupPrivilegeValueA(NULL, "SeSecurityPrivilege", &tok_priv.Privileges[2].Luid)) {
		overall_error = GetLastError();
		CloseHandle(token);
		token = INVALID_HANDLE_VALUE;
		goto stop;
	}
	SetLastError(ERROR_SUCCESS);
	if (!AdjustTokenPrivileges(token, FALSE, (TOKEN_PRIVILEGES*)&tok_priv, 0, NULL, NULL) ||
		GetLastError() == ERROR_NOT_ALL_ASSIGNED) {
		overall_error = GetLastError() ? GetLastError() : ERROR_PRIVILEGE_NOT_HELD;
		CloseHandle(token);
		token = INVALID_HANDLE_VALUE;
		goto stop;
	}
	CloseHandle(token);
	token = INVALID_HANDLE_VALUE;

	h_aimapi = LoadLibraryA("aimapi.dll");
	ImScsiSetAPIFlags = h_aimapi ? (void*)GetProcAddress(h_aimapi, "ImScsiSetAPIFlags") : NULL;
	ImScsiCreateDevice = h_aimapi ? (void*)GetProcAddress(h_aimapi, "ImScsiCreateDevice") : NULL;
	ImScsiRemoveDeviceByMountPoint = h_aimapi ? (void*)GetProcAddress(h_aimapi, "ImScsiRemoveDeviceByMountPoint") : NULL;

	if (!(buf = VirtualAlloc(NULL, DEF_BUFFER_SIZE + 2 * 32768 * sizeof(WCHAR) + 501 * sizeof(WCHAR), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE))) {
		overall_error = GetLastError();
		goto stop;
	}
	path_source = buf + DEF_BUFFER_SIZE;
	path_dest = path_source + 32768;

	{
		LONG reg_result = RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\AIM-tk", 0,
			KEY_QUERY_VALUE | KEY_SET_VALUE, &reg_key);
		if (reg_result != ERROR_SUCCESS) {
			overall_error = (DWORD)reg_result;
			goto stop;
		}
	}
	value_result = read_wanted_drive(reg_key, &wanted_drive);
	if (value_result != ERROR_SUCCESS) {
		overall_error = (DWORD)value_result;
		RegCloseKey(reg_key);
		goto stop;
	}

	key_name[1] = L'_';
	for (key_name[0] = L'0'; key_name[0] <= L'Z'; key_name[0] == L'9' ? key_name[0] = L'A' : key_name[0]++) {
		if (sync_abort_requested()) break;
		WCHAR *key_ptr = key_name[0] == wanted_drive ? &key_name[2] : key_name;
		ULONGLONG now_value_local;
		BOOL due_periodic;

		lstrcpyW(&key_name[2], L"SyncFlags");
		value_result = read_optional_profile_dword(reg_key, key_ptr, 0, &flags);
		if (value_result != ERROR_SUCCESS) {
			set_sync_error((DWORD)value_result);
			if (!overall_error) overall_error = (DWORD)value_result;
			continue;
		}
		if (flags & ~0x1FUL) {
			set_sync_error(ERROR_INVALID_DATA);
			if (!overall_error) overall_error = ERROR_INVALID_DATA;
			continue;
		}

		lstrcpyW(&key_name[2], L"SyncInterval");
		value_result = read_optional_profile_dword(reg_key, key_ptr, 0, &sync_interval);
		if (value_result != ERROR_SUCCESS) {
			set_sync_error((DWORD)value_result);
			if (!overall_error) overall_error = (DWORD)value_result;
			continue;
		}
		if (sync_interval != 0 && sync_interval != 5 && sync_interval != 15 &&
			sync_interval != 30 && sync_interval != 60) {
			set_sync_error(ERROR_INVALID_DATA);
			if (!overall_error) overall_error = ERROR_INVALID_DATA;
			continue;
		}
		if (mode == SYNC_MODE_SHUTDOWN && !(flags & 1)) continue;
		if (mode == SYNC_MODE_SLEEP && !(flags & SYNC_SLEEP_FLAG)) continue;
		if (mode == SYNC_MODE_PERIODIC && !sync_interval) continue;
		if (mode == SYNC_MODE_MANUAL && !flags && !sync_interval) continue;

		lstrcpyW(&key_name[2], L"ImageFile");
		value_result = read_profile_reg_sz(reg_key, key_ptr, image_file, _countof(image_file));
		if (value_result == ERROR_FILE_NOT_FOUND ||
			(value_result == ERROR_SUCCESS && !image_file[0]))
			continue;
		if (value_result != ERROR_SUCCESS) {
			set_sync_error((DWORD)value_result);
			if (!overall_error) overall_error = (DWORD)value_result;
			continue;
		}
		if (mode == SYNC_MODE_SLEEP && sync_deadline_expired()) { overall_error = ERROR_TIMEOUT; break; }

		GetSystemTimeAsFileTime(&now_ft);
		now_value_local = get_filetime_value(&now_ft);
		due_periodic = TRUE;
		if (mode == SYNC_MODE_PERIODIC) {
			ULONGLONG interval_ticks = (ULONGLONG)sync_interval * 60 * 10000000ULL;
			lstrcpyW(&key_name[2], L"SyncLastSuccess");
			value_result = read_optional_profile_qword(reg_key, key_ptr, 0, &last_success);
			if (value_result != ERROR_SUCCESS) {
				set_sync_error((DWORD)value_result);
				if (!overall_error) overall_error = (DWORD)value_result;
				continue;
			}
			if (last_success && now_value_local >= last_success &&
				now_value_local - last_success < interval_ticks) due_periodic = FALSE;
		}
		if (!due_periodic) continue;

		processed_disks++;
		mounted_image = FALSE;
		start_tick = GetTickCount64();
		sync_files_copied = sync_bytes_copied = sync_files_deleted = 0;
		sync_error_count = sync_first_error = 0;
		disk_error = FALSE;
		lstrcpyW(&key_name[2], L"SyncStatus");
		stored_status = 0;
		value_result = read_optional_profile_dword(reg_key, key_ptr, 0, &stored_status);
		if (value_result != ERROR_SUCCESS)
			set_sync_error((DWORD)value_result);
		if (!write_disk_sync_running_status(reg_key, key_name[0], wanted_drive,
				stored_status, now_value_local))
			set_sync_error(ERROR_WRITE_FAULT);

		lstrcpyW(&key_name[2], L"VolumeID");
		value_result = read_profile_dword(reg_key, key_ptr, &reg_volume_id);
		if (value_result != ERROR_SUCCESS) {
			set_sync_error((DWORD)value_result);
			goto disk_finished;
		}

		// Source volume
		if (key_name[0] <= L'9') {
			lstrcpyW(&key_name[2], L"RDMountPoint");
			value_result = read_profile_reg_sz(reg_key, key_name, mount_point, _countof(mount_point));
			if (value_result != ERROR_SUCCESS) {
				set_sync_error((DWORD)value_result);
				goto disk_finished;
			}
			if (!mount_point[0]) {
				set_sync_error(ERROR_INVALID_NAME);
				goto disk_finished;
			}
		} else {
			mount_point[0] = key_name[0];
			mount_point[1] = L':';
			mount_point[2] = 0;
		}
		if (mount_point[lstrlenW(mount_point) - 1] != L'\\') {
			if (lstrlenW(mount_point) >= _countof(mount_point) - 1) {
				set_sync_error(ERROR_FILENAME_EXCED_RANGE);
				goto disk_finished;
			}
			lstrcatW(mount_point, L"\\");
		}
		if (!GetVolumeInformationW(mount_point, NULL, 0, &volume_id, NULL, NULL, NULL, 0)) {
			set_sync_error(GetLastError());
			goto disk_finished;
		}
		if (volume_id != reg_volume_id) {
			set_sync_error(ERROR_WRONG_DISK);
			goto disk_finished;
		}

		// Destination: folder or image file
		attrib = GetFileAttributesW(image_file);
		dest_is_dir = attrib != INVALID_FILE_ATTRIBUTES && (attrib & FILE_ATTRIBUTE_DIRECTORY);
		mounted_image = FALSE;
		if (dest_is_dir) {
			if (image_file[lstrlenW(image_file) - 1] != L'\\') {
				if (lstrlenW(image_file) >= _countof(image_file) - 1) {
					set_sync_error(ERROR_FILENAME_EXCED_RANGE);
					goto disk_finished;
				}
				lstrcatW(image_file, L"\\");
			}
		} else {
			drive_mask = 0x3ffffff ^ GetLogicalDrives();
			if (!drive_mask || !ImScsiCreateDevice || !ImScsiRemoveDeviceByMountPoint || !ImScsiSetAPIFlags) {
				set_sync_error(drive_mask ? ERROR_PROC_NOT_FOUND : ERROR_NO_MORE_ITEMS);
				goto disk_finished;
			}
			temp_letter[0] = _bit_scan_reverse(drive_mask) + L'A';
			temp_letter[1] = L':';
			temp_letter[2] = L'\\';
			temp_letter[3] = 0;
			ImScsiSetAPIFlags((ULONGLONG)(IMSCSI_API_NO_BROADCAST_NOTIFY | IMSCSI_API_FORCE_DISMOUNT));
			if (!ImScsiCreateDevice(NULL, INVALID_HANDLE_VALUE, NULL, NULL, NULL, NULL, &create_flags, image_file, FALSE, temp_letter, FALSE)) {
				set_sync_error(GetLastError() ? GetLastError() : ERROR_GEN_FAILURE);
				goto disk_finished;
			}
			mounted_image = TRUE;
		}

		// Excluded folders
		sync_excluded = path_dest + 32768;
		lstrcpyW(&key_name[2], L"SyncExcluded");
		{
			DWORD exclusion_error = ERROR_SUCCESS;
			if (!load_sync_excluded_list(reg_key, key_ptr, sync_excluded,
					SYNC_EXCLUDED_MAX_CHARS, &exclusion_error) ||
				!parse_sync_excluded_list(sync_excluded, &exclusion_error)) {
				set_sync_error(exclusion_error ? exclusion_error : ERROR_INVALID_DATA);
				goto disk_finished;
			}
		}

		lstrcpyW(path_source, L"\\\\?\\");
		lstrcpyW(&path_source[4], mount_point);
		i = lstrlenW(path_source);
		base_source = path_source + i;

		lstrcpyW(path_dest, L"\\\\?\\");
		lstrcpyW(dest_is_dir && image_file[0] == L'\\' && image_file[1] == L'\\' ? path_dest : &path_dest[4], dest_is_dir ? image_file : temp_letter);
		j = lstrlenW(path_dest);
		base_dest = path_dest + j;

		scan_dir_copy(i, j);
		/* Pruning is destructive. Do not remove destination-only entries unless
		   the complete source traversal and every file replacement succeeded.
		   Suspend-time work deliberately skips pruning to keep the bounded pass focused. */
		if (mode != SYNC_MODE_SLEEP && (flags & 0x0c) == 0x0c && sync_error_count == 0)
			scan_dir_delete(i, j, FALSE);

		if (mounted_image) {
			if (!ImScsiRemoveDeviceByMountPoint(NULL, temp_letter))
				set_sync_error(GetLastError() ? GetLastError() : ERROR_GEN_FAILURE);
			mounted_image = FALSE;
		}

 disk_finished:
		if (mode == SYNC_MODE_SLEEP) sync_deadline_expired();
		if (mounted_image && ImScsiRemoveDeviceByMountPoint)
			if (!ImScsiRemoveDeviceByMountPoint(NULL, temp_letter)) set_sync_error(GetLastError());
		duration_ms = GetTickCount64() - start_tick;
		disk_error = sync_first_error != ERROR_SUCCESS;
		if (!write_disk_sync_status(reg_key, key_name[0], wanted_drive,
				disk_error ? SYNC_STATUS_FAILED : SYNC_STATUS_SUCCESS,
				disk_error ? sync_first_error : ERROR_SUCCESS, now_value_local, duration_ms)) {
			sync_any_error = TRUE;
			if (!overall_error) overall_error = ERROR_WRITE_FAULT;
		}
		if (disk_error) {
			sync_any_error = TRUE;
			if (!overall_error) overall_error = sync_first_error;
		} else {
			// Keep the legacy global date/time value for older status readers.
		}
	}

	if (processed_disks && !sync_any_error) {
		int date_chars = GetDateFormatW(LOCALE_USER_DEFAULT, DATE_SHORTDATE, NULL, NULL, (WCHAR*)buf, (DEF_BUFFER_SIZE / sizeof(WCHAR)) / 2);
		if (date_chars > 0) {
			((WCHAR*)buf)[date_chars - 1] = L' ';
			GetTimeFormatW(LOCALE_USER_DEFAULT, 0, NULL, NULL, (WCHAR*)buf + date_chars,
				(DEF_BUFFER_SIZE / sizeof(WCHAR)) / 2 - date_chars);
			RegSetValueExW(reg_key, L"LastCompletedSync", 0, REG_SZ, (BYTE*)buf,
				(DWORD)((lstrlenW((WCHAR*)buf) + 1) * sizeof(WCHAR)));
		}
	}

	RegCloseKey(reg_key);
	if (overall_error == ERROR_SUCCESS && sync_any_error) overall_error = sync_first_error ? sync_first_error : ERROR_GEN_FAILURE;
	if (overall_error == ERROR_SUCCESS && !processed_disks &&
		(mode == SYNC_MODE_MANUAL || mode == SYNC_MODE_SLEEP))
		overall_error = ERROR_NOT_FOUND;

stop:
	if (mode == SYNC_MODE_SLEEP) {
		sync_deadline_tick = 0;
		sync_deadline_reported = FALSE;
	}
	if (buf) VirtualFree(buf, 0, MEM_RELEASE);
	buf = NULL;
	if (h_aimapi) FreeLibrary(h_aimapi);
	if (mutex) {
		ReleaseMutex(mutex);
		CloseHandle(mutex);
	}
	
	return overall_error;
}

static DWORD WINAPI shutdown_sync_thread(LPVOID lpParam)
{
	DWORD exit_code = save_ramdisk((LPVOID)(ULONG_PTR)SYNC_MODE_SHUTDOWN);
	InterlockedExchange(&shutdown_sync_exit_code, (LONG)exit_code);
	/* Publish the result before allowing SvcMain to leave its wait. */
	if (stop_event) SetEvent(stop_event);
	return exit_code;
}

static void recover_interrupted_syncs(void)
{
	HANDLE mutex;
	HKEY key;
	DWORD wanted_drive = 'R';
	WCHAR key_name[64];
	int wait_result;

	mutex = CreateMutexW(NULL, FALSE, L"Global\\AIMtkSyncMutex");
	if (!mutex) return;
	wait_result = WaitForSingleObject(mutex, 0);
	if (wait_result != WAIT_OBJECT_0 && wait_result != WAIT_ABANDONED) {
		CloseHandle(mutex);
		return;
	}
	if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\AIM-tk", 0,
		KEY_QUERY_VALUE | KEY_SET_VALUE, &key) == ERROR_SUCCESS) {
		if (read_wanted_drive(key, &wanted_drive) == ERROR_SUCCESS) {
			key_name[1] = L'_';
			for (key_name[0] = L'0'; key_name[0] <= L'Z'; key_name[0] == L'9' ? key_name[0] = L'A' : key_name[0]++) {
				WCHAR *key_ptr = key_name[0] == wanted_drive ? &key_name[2] : key_name;
				DWORD generation = 0, generation_error = ERROR_SUCCESS;
				DWORD status_value = 0;
				BOOL generation_odd = read_disk_sync_generation(key, key_name[0],
					wanted_drive, &generation, &generation_error) && (generation & 1);
				LONG status_result = read_profile_dword(key, key_ptr, &status_value);
				if ((status_result == ERROR_SUCCESS && status_value == SYNC_STATUS_RUNNING) || generation_odd)
					recover_disk_sync_status(key, key_name[0], wanted_drive);
			}
		}
		RegCloseKey(key);
	}
	ReleaseMutex(mutex);
	CloseHandle(mutex);
}

static DWORD WINAPI sleep_sync_thread(LPVOID lpParam)
{
	HANDLE wait_handles[2] = {stop_event, sleep_sync_request_event};
	DWORD wait_result, wait_error;
	for (;;) {
		wait_result = WaitForMultipleObjects(2, wait_handles, FALSE, INFINITE);
		if (wait_result == WAIT_OBJECT_0) return ERROR_SUCCESS;
		if (wait_result == WAIT_OBJECT_0 + 1) {
			save_ramdisk((LPVOID)(ULONG_PTR)SYNC_MODE_SLEEP);
			if (WaitForSingleObject(stop_event, 0) == WAIT_OBJECT_0) return ERROR_SUCCESS;
			continue;
		}
		wait_error = wait_result == WAIT_FAILED ? GetLastError() : ERROR_GEN_FAILURE;
		return wait_error ? wait_error : ERROR_GEN_FAILURE;
	}
}

static DWORD WINAPI periodic_sync_thread(LPVOID lpParam)
{
	DWORD wait_result, wait_error;
	for (;;) {
		/* During shutdown, stay alive but idle until the shutdown sync signals stop_event. */
		if (InterlockedCompareExchange(&shutdown_started, 0, 0)) {
			wait_result = WaitForSingleObject(stop_event, INFINITE);
			if (wait_result == WAIT_OBJECT_0) return ERROR_SUCCESS;
			wait_error = wait_result == WAIT_FAILED ? GetLastError() : ERROR_GEN_FAILURE;
			return wait_error ? wait_error : ERROR_GEN_FAILURE;
		}

		wait_result = WaitForSingleObject(stop_event, PERIODIC_CHECK_MS);
		if (wait_result == WAIT_OBJECT_0) return ERROR_SUCCESS;
		if (wait_result == WAIT_FAILED) {
			wait_error = GetLastError();
			return wait_error ? wait_error : ERROR_GEN_FAILURE;
		}
		if (wait_result != WAIT_TIMEOUT) return ERROR_GEN_FAILURE;
		if (InterlockedCompareExchange(&shutdown_started, 0, 0)) continue;

		wait_result = WaitForSingleObject(stop_event, 0);
		if (wait_result == WAIT_OBJECT_0) return ERROR_SUCCESS;
		if (wait_result == WAIT_FAILED) {
			wait_error = GetLastError();
			return wait_error ? wait_error : ERROR_GEN_FAILURE;
		}
		if (wait_result != WAIT_TIMEOUT) return ERROR_GEN_FAILURE;

		recover_interrupted_syncs();
		save_ramdisk((LPVOID)(ULONG_PTR)SYNC_MODE_PERIODIC);
		if (stop_event && WaitForSingleObject(stop_event, 0) == WAIT_OBJECT_0)
			return ERROR_SUCCESS;
	}
}


static DWORD __stdcall HandlerEx(DWORD dwControl, DWORD dwEventType, LPVOID lpEventData, LPVOID lpContext)
{
	switch (dwControl)
	{
		case SERVICE_CONTROL_PRESHUTDOWN:
		case SERVICE_CONTROL_SHUTDOWN:
		{
			HANDLE thread;
			if (InterlockedCompareExchange(&shutdown_started, 1, 0) != 0) return NO_ERROR;
			service_begin_stop_pending(SERVICE_SHUTDOWN_WAIT_HINT_MS);
			thread = CreateThread(NULL, 0, shutdown_sync_thread, NULL, 0, NULL);
			if (thread) CloseHandle(thread);
			else {
				DWORD error = GetLastError();
				if (!error) error = ERROR_NOT_ENOUGH_MEMORY;
				InterlockedExchange(&shutdown_sync_exit_code, (LONG)error);
				if (stop_event) SetEvent(stop_event);
			}
			return NO_ERROR;
		}

		case SERVICE_CONTROL_POWEREVENT:
			if ((dwEventType == PBT_APMSUSPEND || dwEventType == PBT_APMRESUMECRITICAL) && sleep_sync_request_event &&
				!InterlockedCompareExchange(&shutdown_started, 0, 0))
				SetEvent(sleep_sync_request_event);
			return NO_ERROR;

		case SERVICE_CONTROL_STOP:
			if (InterlockedCompareExchange(&shutdown_started, 0, 0)) return NO_ERROR;
			service_begin_stop_pending(SERVICE_STOP_WAIT_HINT_MS);
			if (stop_event) SetEvent(stop_event);
			return NO_ERROR;

		case SERVICE_CONTROL_INTERROGATE:
			return NO_ERROR;

		default:
			return ERROR_CALL_NOT_IMPLEMENTED;
	}
}


static void service_report_stopped(DWORD error_code)
{
	if (service_status_lock_initialized) EnterCriticalSection(&service_status_lock);
	SvcStatus.dwCurrentState = SERVICE_STOPPED;
	SvcStatus.dwControlsAccepted = 0;
	SvcStatus.dwWin32ExitCode = error_code;
	SvcStatus.dwServiceSpecificExitCode = 0;
	SvcStatus.dwCheckPoint = 0;
	SvcStatus.dwWaitHint = 0;
	InterlockedExchange(&service_stop_pending, 0);
	if (SvcStatusHandle && !SetServiceStatus(SvcStatusHandle, &SvcStatus) && !error_code)
		error_code = GetLastError();
	if (service_status_lock_initialized) LeaveCriticalSection(&service_status_lock);
	svc_main_exit_code = error_code;
}

static void __stdcall SvcMain(DWORD dwArgc, LPTSTR *lpszArgv)
{
	HANDLE periodic_thread = NULL, sleep_thread = NULL;
	HANDLE worker_wait_handles[3], failed_thread = NULL;
	DWORD startup_error = ERROR_SUCCESS, wait_result, stop_result, worker_exit_code;

	SvcStatusHandle = RegisterServiceCtrlHandlerEx(L"", HandlerEx, NULL);
	if (!SvcStatusHandle) {
		svc_main_exit_code = GetLastError();
		if (!svc_main_exit_code) svc_main_exit_code = ERROR_GEN_FAILURE;
		return;
	}

	EnterCriticalSection(&service_status_lock);
	SvcStatus.dwCurrentState = SERVICE_START_PENDING;
	SvcStatus.dwControlsAccepted = 0;
	SvcStatus.dwWin32ExitCode = NO_ERROR;
	SvcStatus.dwCheckPoint = 1;
	SvcStatus.dwWaitHint = 60000;
	if (!SetServiceStatus(SvcStatusHandle, &SvcStatus)) {
		startup_error = GetLastError();
		if (!startup_error) startup_error = ERROR_GEN_FAILURE;
	}
	LeaveCriticalSection(&service_status_lock);
	if (startup_error) goto startup_failed;

	recover_interrupted_syncs();
	periodic_thread = CreateThread(NULL, 0, periodic_sync_thread, NULL, 0, NULL);
	if (!periodic_thread) {
		startup_error = GetLastError();
		if (!startup_error) startup_error = ERROR_NOT_ENOUGH_MEMORY;
		goto startup_failed;
	}
	sleep_thread = CreateThread(NULL, 0, sleep_sync_thread, NULL, 0, NULL);
	if (!sleep_thread) {
		startup_error = GetLastError();
		if (!startup_error) startup_error = ERROR_NOT_ENOUGH_MEMORY;
		goto startup_failed;
	}

	EnterCriticalSection(&service_status_lock);
	SvcStatus.dwCurrentState = SERVICE_RUNNING;
	SvcStatus.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_PRESHUTDOWN |
		SERVICE_ACCEPT_SHUTDOWN | SERVICE_ACCEPT_POWEREVENT;
	SvcStatus.dwWin32ExitCode = NO_ERROR;
	SvcStatus.dwCheckPoint = 0;
	SvcStatus.dwWaitHint = 0;
	if (!SetServiceStatus(SvcStatusHandle, &SvcStatus)) {
		startup_error = GetLastError();
		if (!startup_error) startup_error = ERROR_GEN_FAILURE;
	}
	LeaveCriticalSection(&service_status_lock);
	if (startup_error) goto startup_failed;

	worker_wait_handles[0] = stop_event;
	worker_wait_handles[1] = periodic_thread;
	worker_wait_handles[2] = sleep_thread;
	wait_result = WaitForMultipleObjects(3, worker_wait_handles, FALSE, INFINITE);
	if (wait_result == WAIT_OBJECT_0 + 1)
		failed_thread = periodic_thread;
	else if (wait_result == WAIT_OBJECT_0 + 2)
		failed_thread = sleep_thread;
	else if (wait_result != WAIT_OBJECT_0) {
		startup_error = wait_result == WAIT_FAILED ? GetLastError() : ERROR_GEN_FAILURE;
		if (!startup_error) startup_error = ERROR_GEN_FAILURE;
	}

	/* A stop request can race with a worker becoming signaled. Prefer the
	   explicit stop event; otherwise treat an exited worker as service failure. */
	if (wait_result == WAIT_OBJECT_0 && !startup_error &&
		InterlockedCompareExchange(&shutdown_started, 0, 0)) {
		startup_error = (DWORD)InterlockedCompareExchange(&shutdown_sync_exit_code, 0, 0);
	}

	if (failed_thread) {
		stop_result = WaitForSingleObject(stop_event, 0);
		if (stop_result == WAIT_TIMEOUT) {
			if (!GetExitCodeThread(failed_thread, &worker_exit_code)) {
				startup_error = GetLastError();
				if (!startup_error) startup_error = ERROR_GEN_FAILURE;
			} else {
				startup_error = worker_exit_code ? worker_exit_code : ERROR_SERVICE_NOT_ACTIVE;
			}
		} else if (stop_result != WAIT_OBJECT_0) {
			startup_error = stop_result == WAIT_FAILED ? GetLastError() : ERROR_GEN_FAILURE;
			if (!startup_error) startup_error = ERROR_GEN_FAILURE;
		}
	}

	if (startup_error) {
		/* Wake the surviving worker and make the SCM aware that the service is stopping. */
		service_begin_stop_pending(SERVICE_STOP_WAIT_HINT_MS);
		SetEvent(stop_event);
	}

	if (periodic_thread) {
		if (WaitForSingleObject(periodic_thread, INFINITE) != WAIT_OBJECT_0 && !startup_error) {
			startup_error = GetLastError();
			if (!startup_error) startup_error = ERROR_GEN_FAILURE;
		}
		CloseHandle(periodic_thread);
	}
	if (sleep_thread) {
		if (WaitForSingleObject(sleep_thread, INFINITE) != WAIT_OBJECT_0 && !startup_error) {
			startup_error = GetLastError();
			if (!startup_error) startup_error = ERROR_GEN_FAILURE;
		}
		CloseHandle(sleep_thread);
	}
	service_report_stopped(startup_error);
	return;

startup_failed:
	service_begin_stop_pending(SERVICE_STOP_WAIT_HINT_MS);
	/* Do not advertise a partially initialized service. Stop and join any
	   worker that did start before reporting the startup error to the SCM. */
	if (stop_event) SetEvent(stop_event);
	if (periodic_thread) {
		WaitForSingleObject(periodic_thread, INFINITE);
		CloseHandle(periodic_thread);
	}
	if (sleep_thread) {
		WaitForSingleObject(sleep_thread, INFINITE);
		CloseHandle(sleep_thread);
	}
	service_report_stopped(startup_error);
}

int __stdcall wWinMain(HINSTANCE hinstance, HINSTANCE hPrevInstance, LPWSTR lpCmdLine, int nCmdShow)
{
	SERVICE_TABLE_ENTRY DispatchTable[] = {{L"", SvcMain}, {NULL, NULL}};
	WCHAR *command_line;
	DWORD exit_code = ERROR_SUCCESS;

	command_line = GetCommandLine();
	command_line += lstrlenW(command_line);
	if (command_line - GetCommandLine() >= 4 && !lstrcmpiW(command_line - 4, L"SYNC")) {
		exit_code = save_ramdisk((LPVOID)(ULONG_PTR)SYNC_MODE_MANUAL);
	} else {
		stop_event = CreateEvent(NULL, TRUE, FALSE, NULL);
		if (!stop_event) {
			exit_code = GetLastError();
			if (!exit_code) exit_code = ERROR_GEN_FAILURE;
		} else {
			sleep_sync_request_event = CreateEvent(NULL, FALSE, FALSE, NULL);
			if (!sleep_sync_request_event) {
				exit_code = GetLastError();
				if (!exit_code) exit_code = ERROR_GEN_FAILURE;
			} else {
				InitializeCriticalSection(&service_status_lock);
				service_status_lock_initialized = TRUE;
				if (!StartServiceCtrlDispatcher(DispatchTable)) {
					exit_code = GetLastError();
					if (!exit_code) exit_code = ERROR_GEN_FAILURE;
				} else if (svc_main_exit_code != ERROR_SUCCESS) {
					exit_code = svc_main_exit_code;
				}
				DeleteCriticalSection(&service_status_lock);
				service_status_lock_initialized = FALSE;
			}
		}
	}

	if (sleep_sync_request_event) CloseHandle(sleep_sync_request_event);
	if (stop_event) CloseHandle(stop_event);
	ExitProcess(exit_code);
}
