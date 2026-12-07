/*
 * AIM Toolkit first-party configuration CLI.
 * Exports/imports the supported AIM-tk registry configuration as versioned JSON.
 * Import is a merge: unspecified registry values are retained.
 */
#define WIN32_LEAN_AND_MEAN
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#include <windows.h>
#include "..\inc\folders.h"
#include <stdio.h>
#include "..\inc\telemetry.h"
#include <stdlib.h>
#include <stdint.h>
#include <wchar.h>
#include <wctype.h>
#include <limits.h>
#include <string.h>
#ifndef _countof
#define _countof(a) (sizeof(a) / sizeof((a)[0]))
#endif

#define AIMTK_REG_PATH L"SOFTWARE\\AIM-tk"
#define JSON_FORMAT L"AIMToolkitConfig"
#define JSON_VERSION 1UL
#define MAX_JSON_BYTES (1024UL * 1024UL)
#define MAX_TOKENS 32768
#define MAX_JSON_DEPTH 64
#define MAX_PROFILES 36
#define MAX_FIELDS 32
#define MAX_STRING_CHARS AIMTK_AUTO_FOLDER_LIST_MAX_CHARS
#define MAX_CHANGES (MAX_PROFILES * MAX_FIELDS + MAX_FIELDS)
#define WATCH_DEFAULT_INTERVAL_MS 1000UL
#define WATCH_MIN_INTERVAL_MS 250UL
#define WATCH_MAX_INTERVAL_MS 60000UL

typedef struct _FIELD_DEF {
    const WCHAR *name;
    DWORD type;
    DWORD max_chars;
} FIELD_DEF;

static const FIELD_DEF g_fields[] = {
    {L"DriveSize", REG_DWORD, 0},
    {L"Unit", REG_DWORD, 0},
    {L"Dynamic", REG_DWORD, 0},
    {L"WantedDrive", REG_DWORD, 0},
    {L"FileSystem", REG_DWORD, 0},
    {L"WinBoot", REG_DWORD, 0},
    {L"TempFolder", REG_DWORD, 0},
    {L"AutoFolders", REG_SZ, AIMTK_AUTO_FOLDER_LIST_MAX_CHARS},
    {L"Cluster", REG_DWORD, 0},
    {L"Label", REG_SZ, 33},
    {L"QuickFormat", REG_DWORD, 0},
    {L"Awealloc", REG_DWORD, 0},
    {L"Removable", REG_DWORD, 0},
    {L"SectorSize", REG_DWORD, 0},
    {L"DynMethod", REG_DWORD, 0},
    {L"CleanRatio", REG_DWORD, 0},
    {L"CleanTimer", REG_DWORD, 0},
    {L"MaxActivity", REG_DWORD, 0},
    {L"BlockSize", REG_DWORD, 0},
    {L"NumaNode", REG_DWORD, 0},
    {L"RDMountPoint", REG_SZ, MAX_PATH},
    {L"RunObject", REG_SZ, MAX_PATH},
    {L"ImageFile", REG_SZ, MAX_PATH + 1},
    {L"SyncFlags", REG_DWORD, 0},
    {L"SyncExcluded", REG_SZ, 500},
    {L"SyncInterval", REG_DWORD, 0},
    {L"VolumeID", REG_DWORD, 0},
    {L"RDUseMP", REG_DWORD, 0},
    {L"RDMountCurrent", REG_DWORD, 0},
    {L"ShowExplorer", REG_DWORD, 0}
};
#define FIELD_COUNT ((DWORD)(sizeof(g_fields) / sizeof(g_fields[0])))

typedef struct _SETTING {
    WCHAR name[64];
    DWORD type;
    DWORD number;
    WCHAR string_value[MAX_STRING_CHARS];
} SETTING;

typedef struct _PROFILE {
    WCHAR slot;
    SETTING settings[MAX_FIELDS];
    DWORD count;
} PROFILE;

typedef struct _CONFIG {
    SETTING defaults[MAX_FIELDS];
    DWORD default_count;
    PROFILE profiles[MAX_PROFILES];
    DWORD profile_count;
} CONFIG;

typedef enum _JSON_TYPE {
    JT_OBJECT, JT_ARRAY, JT_STRING, JT_PRIMITIVE
} JSON_TYPE;

typedef struct _JSON_TOKEN {
    JSON_TYPE type;
    int start;
    int end;
    int parent;
    int depth;
    int children;
} JSON_TOKEN;

typedef struct _JSON_PARSER {
    const WCHAR *text;
    size_t length;
    size_t position;
    JSON_TOKEN *tokens;
    int count;
    int capacity;
    WCHAR error[160];
} JSON_PARSER;

typedef struct _WBUF {
    WCHAR *data;
    size_t length;
    size_t capacity;
    BOOL failed;
} WBUF;

static volatile LONG g_watch_stop_requested = 0;

typedef struct _SYNC_STATUS_SNAPSHOT {
    BOOL available;
    BOOL snapshot_consistent;
    DWORD generation;
    DWORD status;
    DWORD interrupted;
    DWORD last_error;
    DWORD error_count;
    ULONGLONG last_attempt;
    ULONGLONG last_success;
    ULONGLONG last_duration_ms;
    ULONGLONG files_copied;
    ULONGLONG bytes_copied;
    ULONGLONG files_deleted;
    DWORD windows_error;
} SYNC_STATUS_SNAPSHOT;

typedef struct _WRITE_ITEM {
    WCHAR name[96];
    DWORD type;
    BYTE *new_data;
    DWORD new_size;
    BOOL old_exists;
    DWORD old_type;
    BYTE *old_data;
    DWORD old_size;
} WRITE_ITEM;

static const FIELD_DEF *find_field(LPCWSTR name)
{
    DWORD i;
    for (i = 0; i < FIELD_COUNT; ++i)
        if (!_wcsicmp(g_fields[i].name, name))
            return &g_fields[i];
    return NULL;
}

static BOOL profile_field_allowed(LPCWSTR name)
{
    return _wcsicmp(name, L"WantedDrive") && _wcsicmp(name, L"WinBoot") &&
        _wcsicmp(name, L"RDUseMP") && _wcsicmp(name, L"RDMountCurrent") &&
        _wcsicmp(name, L"ShowExplorer");
}

static BOOL valid_slot(WCHAR slot)
{
    return (slot >= L'A' && slot <= L'Z') || (slot >= L'0' && slot <= L'9');
}

static BOOL validate_number(LPCWSTR name, DWORD value)
{
    if (!_wcsicmp(name, L"Unit")) return value <= 2;
    if (!_wcsicmp(name, L"DriveSize")) return value > 0;
    if (!_wcsicmp(name, L"Cluster")) return value <= 8;
    if (!_wcsicmp(name, L"BlockSize")) return value >= 12 && value <= 30;
    if (!_wcsicmp(name, L"DynMethod") || !_wcsicmp(name, L"Awealloc")) return value <= 2;
    if (!_wcsicmp(name, L"Dynamic") || !_wcsicmp(name, L"WinBoot") ||
        !_wcsicmp(name, L"TempFolder") || !_wcsicmp(name, L"QuickFormat") ||
        !_wcsicmp(name, L"Removable") || !_wcsicmp(name, L"RDMountCurrent") ||
        !_wcsicmp(name, L"RDUseMP") || !_wcsicmp(name, L"ShowExplorer"))
        return value <= 1;
    if (!_wcsicmp(name, L"WantedDrive"))
        return value >= (DWORD)L'A' && value <= (DWORD)L'Z';
    if (!_wcsicmp(name, L"FileSystem"))
        return (value & ~0x0000FF03UL) == 0 &&
            (value & 0xffUL) <= 3 && ((value >> 8) & 0xffUL) <= 1;
    if (!_wcsicmp(name, L"SectorSize"))
        return value == 512 || value == 4096;
    if (!_wcsicmp(name, L"NumaNode"))
        return value == 0xFFFFFFFFUL || value == 0xFFFFFFFEUL || value <= 0xFFFFUL;
    if (!_wcsicmp(name, L"SyncFlags")) return (value & ~0x1FUL) == 0;
    if (!_wcsicmp(name, L"SyncInterval"))
        return value == 0 || value == 5 || value == 15 || value == 30 || value == 60;
    return TRUE;
}

static BOOL set_setting(SETTING *setting, LPCWSTR name, const FIELD_DEF *field,
    BOOL is_string, DWORD number, LPCWSTR string_value)
{
    size_t length;
    if (!setting || !name || !field) return FALSE;
    ZeroMemory(setting, sizeof(*setting));
    if (wcslen(name) >= _countof(setting->name)) return FALSE;
    wcscpy(setting->name, name);
    setting->type = field->type;

    if (field->type == REG_DWORD) {
        if (is_string || !validate_number(name, number)) return FALSE;
        setting->number = number;
    } else {
        if (!is_string || !string_value) return FALSE;
        length = wcslen(string_value);
        if (length >= field->max_chars || length >= _countof(setting->string_value))
            return FALSE;
        if (!_wcsicmp(name, L"AutoFolders") &&
            !AIMTKValidateAutoFolderList(string_value, AIMTK_AUTO_FOLDER_LIST_MAX_CHARS, NULL)) {
            fwprintf(stderr, L"Field 'AutoFolders' must contain only safe relative folder paths, one per line.\n");
            return FALSE;
        }
        wcscpy(setting->string_value, string_value);
    }
    return TRUE;
}

static BOOL add_setting(SETTING *items, DWORD *count, LPCWSTR name,
    BOOL is_string, DWORD number, LPCWSTR string_value)
{
    const FIELD_DEF *field = find_field(name);
    DWORD i;
    if (!field || !items || !count || *count >= MAX_FIELDS) return FALSE;
    for (i = 0; i < *count; ++i)
        if (!_wcsicmp(items[i].name, name)) return FALSE;
    if (!set_setting(&items[*count], name, field, is_string, number, string_value))
        return FALSE;
    ++(*count);
    return TRUE;
}

/* Registry snapshot helpers. 0 = absent, 1 = read, -1 = malformed/error. */
static int registry_read_setting(HKEY key, LPCWSTR value_name, SETTING *setting)
{
    const FIELD_DEF *field = find_field(value_name);
    DWORD type = 0, size;
    BYTE data[MAX_STRING_CHARS * sizeof(WCHAR)];
    if (!field || !key || !setting) return -1;
    size = sizeof(data);
    if (RegQueryValueExW(key, value_name, NULL, &type, data, &size) == ERROR_FILE_NOT_FOUND)
        return 0;
    if (type != field->type) return -1;

    if (field->type == REG_DWORD) {
        DWORD value;
        if (size != sizeof(DWORD)) return -1;
        CopyMemory(&value, data, sizeof value);
        if (!set_setting(setting, field->name, field, FALSE, value, NULL)) return -1;
    } else {
        if (size < sizeof(WCHAR) || size > field->max_chars * sizeof(WCHAR) ||
            (size % sizeof(WCHAR)) != 0 || ((WCHAR*)data)[size / sizeof(WCHAR) - 1] != 0 ||
            wcslen((WCHAR*)data) != size / sizeof(WCHAR) - 1)
            return -1;
        if (!set_setting(setting, field->name, field, TRUE, 0, (WCHAR*)data)) return -1;
    }
    return 1;
}

static BOOL load_registry_config(CONFIG *config)
{
    HKEY key = NULL;
    DWORD i;
    WCHAR name[96];
    PROFILE *profile;
    LONG error;
    ZeroMemory(config, sizeof(*config));
    error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, AIMTK_REG_PATH, 0, KEY_QUERY_VALUE, &key);
    if (error != ERROR_SUCCESS) {
        fwprintf(stderr, L"Cannot open HKLM\\%ls (Windows error %ld).\n", AIMTK_REG_PATH, error);
        return FALSE;
    }

    for (i = 0; i < FIELD_COUNT; ++i) {
        SETTING value;
        int result = registry_read_setting(key, g_fields[i].name, &value);
        if (result < 0) {
            fwprintf(stderr, L"Unexpected registry type or data for '%ls'. Export aborted.\n", g_fields[i].name);
            RegCloseKey(key);
            return FALSE;
        }
        if (result > 0) config->defaults[config->default_count++] = value;
    }

    for (i = 0; i < 36; ++i) {
        WCHAR slot = i < 10 ? (WCHAR)(L'0' + i) : (WCHAR)(L'A' + i - 10);
        DWORD j;
        profile = &config->profiles[config->profile_count];
        ZeroMemory(profile, sizeof(*profile));
        profile->slot = slot;
        for (j = 0; j < FIELD_COUNT; ++j) {
            SETTING value;
            if (!profile_field_allowed(g_fields[j].name)) continue;
            _snwprintf(name, _countof(name), L"%lc_%ls", slot, g_fields[j].name);
            name[_countof(name) - 1] = 0;
            {
                int result = registry_read_setting(key, name, &value);
                if (result < 0) {
                    fwprintf(stderr, L"Unexpected registry type or data for '%ls'. Export aborted.\n", name);
                    RegCloseKey(key);
                    return FALSE;
                }
                if (result > 0) {
                    wcscpy(value.name, g_fields[j].name);
                    profile->settings[profile->count++] = value;
                }
            }
        }
        if (profile->count) ++config->profile_count;
    }

    RegCloseKey(key);
    return TRUE;
}

static void wbuf_reserve(WBUF *buffer, size_t extra)
{
    size_t needed, capacity;
    WCHAR *next;
    if (buffer->failed) return;
    if (extra > SIZE_MAX - buffer->length - 1) {
        buffer->failed = TRUE;
        return;
    }
    needed = buffer->length + extra + 1;
    if (needed <= buffer->capacity) return;
    capacity = buffer->capacity ? buffer->capacity : 1024;
    while (capacity < needed) {
        if (capacity > SIZE_MAX / 2 / sizeof(WCHAR)) {
            buffer->failed = TRUE;
            return;
        }
        capacity *= 2;
    }
    next = (WCHAR*)realloc(buffer->data, capacity * sizeof(WCHAR));
    if (!next) {
        buffer->failed = TRUE;
        return;
    }
    buffer->data = next;
    buffer->capacity = capacity;
}

static void wbuf_text(WBUF *buffer, LPCWSTR text)
{
    size_t length = wcslen(text);
    wbuf_reserve(buffer, length);
    if (buffer->failed) return;
    CopyMemory(buffer->data + buffer->length, text, length * sizeof(WCHAR));
    buffer->length += length;
    buffer->data[buffer->length] = 0;
}

static void wbuf_char(WBUF *buffer, WCHAR value)
{
    wbuf_reserve(buffer, 1);
    if (buffer->failed) return;
    buffer->data[buffer->length++] = value;
    buffer->data[buffer->length] = 0;
}

static void wbuf_number(WBUF *buffer, DWORD value)
{
    WCHAR number[24];
    _snwprintf(number, _countof(number), L"%lu", value);
    number[_countof(number) - 1] = 0;
    wbuf_text(buffer, number);
}

static void wbuf_json_string(WBUF *buffer, LPCWSTR value)
{
    const WCHAR *p;
    WCHAR escaped[7];
    wbuf_char(buffer, L'"');
    for (p = value; *p; ++p) {
        switch (*p) {
        case L'"': wbuf_text(buffer, L"\\\""); break;
        case L'\\': wbuf_text(buffer, L"\\\\"); break;
        case L'\b': wbuf_text(buffer, L"\\b"); break;
        case L'\f': wbuf_text(buffer, L"\\f"); break;
        case L'\n': wbuf_text(buffer, L"\\n"); break;
        case L'\r': wbuf_text(buffer, L"\\r"); break;
        case L'\t': wbuf_text(buffer, L"\\t"); break;
        default:
            if (*p < 0x20) {
                _snwprintf(escaped, _countof(escaped), L"\\u%04X", (unsigned int)*p);
                escaped[_countof(escaped) - 1] = 0;
                wbuf_text(buffer, escaped);
            } else wbuf_char(buffer, *p);
        }
    }
    wbuf_char(buffer, L'"');
}

static void serialize_settings(WBUF *buffer, const SETTING *settings, DWORD count)
{
    DWORD i;
    wbuf_char(buffer, L'{');
    for (i = 0; i < count; ++i) {
        if (i) wbuf_char(buffer, L',');
        wbuf_json_string(buffer, settings[i].name);
        wbuf_char(buffer, L':');
        if (settings[i].type == REG_DWORD && _wcsicmp(settings[i].name, L"WantedDrive"))
            wbuf_number(buffer, settings[i].number);
        else if (!_wcsicmp(settings[i].name, L"WantedDrive")) {
            WCHAR drive[2] = {(WCHAR)settings[i].number, 0};
            wbuf_json_string(buffer, drive);
        } else wbuf_json_string(buffer, settings[i].string_value);
    }
    wbuf_char(buffer, L'}');
}

static BOOL install_export_file(LPCWSTR temporary_path, LPCWSTR path,
    DWORD *error_out)
{
    DWORD attributes, error;

    attributes = GetFileAttributesW(path);
    if (attributes != INVALID_FILE_ATTRIBUTES) {
        if (ReplaceFileW(path, temporary_path, NULL, 0, NULL, NULL))
            return TRUE;
        error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND)
            goto failed;
    } else {
        error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND)
            goto failed;
    }

    if (MoveFileExW(temporary_path, path, MOVEFILE_WRITE_THROUGH))
        return TRUE;

    error = GetLastError();
    if (error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS) {
        if (ReplaceFileW(path, temporary_path, NULL, 0, NULL, NULL))
            return TRUE;
        error = GetLastError();
    }

failed:
    if (error_out) *error_out = error;
    return FALSE;
}

static BOOL write_utf8_file(LPCWSTR path, const WBUF *buffer)
{
    HANDLE file = INVALID_HANDLE_VALUE;
    WCHAR *temporary_path = NULL;
    const WCHAR *backslash, *forwardslash, *last_separator;
    size_t prefix_chars, temporary_chars;
    DWORD offset = 0, written = 0, attempt, error = ERROR_SUCCESS;
    int bytes, suffix_chars;
    char *utf8 = NULL;
    BOOL temporary_created = FALSE, result = FALSE;

    if (!path || !path[0] || !buffer || buffer->failed || !buffer->data ||
        buffer->length > INT_MAX) {
        error = ERROR_INVALID_PARAMETER;
        goto cleanup;
    }

    bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
        buffer->data, (int)buffer->length, NULL, 0, NULL, NULL);
    if (bytes <= 0) {
        error = GetLastError();
        goto cleanup;
    }
    utf8 = (char*)malloc((size_t)bytes);
    if (!utf8) {
        error = ERROR_NOT_ENOUGH_MEMORY;
        goto cleanup;
    }
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
            buffer->data, (int)buffer->length, utf8, bytes, NULL, NULL)) {
        error = GetLastError();
        goto cleanup;
    }

    backslash = wcsrchr(path, L'\\');
    forwardslash = wcsrchr(path, L'/');
    last_separator = backslash;
    if (!last_separator || (forwardslash && forwardslash > last_separator))
        last_separator = forwardslash;
    prefix_chars = last_separator ? (size_t)(last_separator - path + 1) : 0;
    if (!last_separator && path[0] && path[1] == L':')
        prefix_chars = 2; /* Preserve drive-relative paths such as C:export.json. */
    if (prefix_chars > SIZE_MAX / sizeof(WCHAR) - 48) {
        error = ERROR_NOT_ENOUGH_MEMORY;
        goto cleanup;
    }
    temporary_chars = prefix_chars + 48;
    temporary_path = (WCHAR*)malloc(temporary_chars * sizeof(WCHAR));
    if (!temporary_path) {
        error = ERROR_NOT_ENOUGH_MEMORY;
        goto cleanup;
    }
    if (prefix_chars)
        CopyMemory(temporary_path, path, prefix_chars * sizeof(WCHAR));
    temporary_path[prefix_chars] = 0;

    for (attempt = 0; attempt < 32; ++attempt) {
        suffix_chars = _snwprintf(temporary_path + prefix_chars,
            temporary_chars - prefix_chars, L".aimtk-%lu-%llu-%lu.tmp",
            GetCurrentProcessId(), (unsigned long long)GetTickCount64(), attempt);
        if (suffix_chars < 0 || (size_t)suffix_chars >= temporary_chars - prefix_chars) {
            error = ERROR_FILENAME_EXCED_RANGE;
            goto cleanup;
        }
        file = CreateFileW(temporary_path, GENERIC_WRITE, 0, NULL, CREATE_NEW,
            FILE_ATTRIBUTE_TEMPORARY, NULL);
        if (file != INVALID_HANDLE_VALUE) {
            temporary_created = TRUE;
            break;
        }
        error = GetLastError();
        if (error != ERROR_FILE_EXISTS && error != ERROR_ALREADY_EXISTS)
            goto cleanup;
    }
    if (file == INVALID_HANDLE_VALUE) {
        if (error == ERROR_SUCCESS) error = ERROR_FILE_EXISTS;
        goto cleanup;
    }

    while (offset < (DWORD)bytes) {
        DWORD remaining = (DWORD)bytes - offset;
        if (!WriteFile(file, utf8 + offset, remaining, &written, NULL)) {
            error = GetLastError();
            goto cleanup;
        }
        if (!written) {
            error = ERROR_WRITE_FAULT;
            goto cleanup;
        }
        offset += written;
    }
    if (!FlushFileBuffers(file)) {
        error = GetLastError();
        goto cleanup;
    }
    if (!CloseHandle(file)) {
        error = GetLastError();
        goto cleanup;
    }
    file = INVALID_HANDLE_VALUE;

    if (!install_export_file(temporary_path, path, &error))
        goto cleanup;
    result = TRUE;

cleanup:
    if (file != INVALID_HANDLE_VALUE)
        CloseHandle(file);
    if (!result && temporary_created && temporary_path)
        DeleteFileW(temporary_path);
    if (!result)
        fwprintf(stderr, L"Could not install JSON export at '%ls' (Windows error %lu). The destination was not opened for writing.\n",
            path ? path : L"(null)", error ? error : ERROR_WRITE_FAULT);
    free(temporary_path);
    free(utf8);
    return result;
}

static BOOL export_config(LPCWSTR path)
{
    CONFIG *config = (CONFIG*)calloc(1, sizeof(CONFIG));
    WBUF buffer = {0};
    DWORD i;
    if (!config) return FALSE;
    if (!load_registry_config(config)) { free(config); return FALSE; }
    wbuf_text(&buffer, L"{\n  \"format\": ");
    wbuf_json_string(&buffer, JSON_FORMAT);
    wbuf_text(&buffer, L",\n  \"version\": 1,\n  \"defaults\": ");
    serialize_settings(&buffer, config->defaults, config->default_count);
    wbuf_text(&buffer, L",\n  \"profiles\": [");
    for (i = 0; i < config->profile_count; ++i) {
        PROFILE *profile = &config->profiles[i];
        if (i) wbuf_char(&buffer, L',');
        wbuf_text(&buffer, L"\n    {\"slot\": ");
        {
            WCHAR slot[2] = {profile->slot, 0};
            wbuf_json_string(&buffer, slot);
        }
        wbuf_text(&buffer, L", \"settings\": ");
        serialize_settings(&buffer, profile->settings, profile->count);
        wbuf_char(&buffer, L'}');
    }
    if (config->profile_count) wbuf_char(&buffer, L'\n');
    wbuf_text(&buffer, L"  ]\n}\n");
    if (buffer.failed) {
        fwprintf(stderr, L"Out of memory while building JSON document.\n");
        free(buffer.data);
        free(config);
        return FALSE;
    }
    if (!write_utf8_file(path, &buffer)) {
        free(buffer.data);
        free(config);
        return FALSE;
    }
    free(buffer.data);
    wprintf(L"Exported %lu defaults and %lu profile(s) to %ls.\n",
        config->default_count, config->profile_count, path);
    free(config);
    return TRUE;
}

static void skip_space(JSON_PARSER *parser)
{
    while (parser->position < parser->length &&
        (parser->text[parser->position] == L' ' ||
         parser->text[parser->position] == L'\t' ||
         parser->text[parser->position] == L'\r' ||
         parser->text[parser->position] == L'\n'))
        ++parser->position;
}

static int new_token(JSON_PARSER *parser, JSON_TYPE type, int start, int parent)
{
    JSON_TOKEN *token;
    if (parent >= 0 && parser->tokens[parent].depth >= MAX_JSON_DEPTH) {
        wcscpy(parser->error, L"JSON nesting exceeds the supported depth");
        return -1;
    }
    if (parser->count >= parser->capacity) {
        wcscpy(parser->error, L"JSON document contains too many tokens");
        return -1;
    }
    token = &parser->tokens[parser->count];
    token->type = type;
    token->start = start;
    token->end = -1;
    token->parent = parent;
    token->depth = parent < 0 ? 0 : parser->tokens[parent].depth + 1;
    token->children = 0;
    if (parent >= 0) ++parser->tokens[parent].children;
    return parser->count++;
}

static BOOL parse_string_token(JSON_PARSER *parser, int parent, int *out_index)
{
    int token, start;
    ++parser->position; /* opening quote */
    start = (int)parser->position;
    while (parser->position < parser->length) {
        WCHAR ch = parser->text[parser->position];
        if (ch == L'"') {
            token = new_token(parser, JT_STRING, start, parent);
            if (token < 0) return FALSE;
            parser->tokens[token].end = (int)parser->position;
            ++parser->position;
            *out_index = token;
            return TRUE;
        }
        if (ch < 0x20) {
            wcscpy(parser->error, L"Unescaped control character in JSON string");
            return FALSE;
        }
        if (ch == L'\\') {
            WCHAR esc;
            ++parser->position;
            if (parser->position >= parser->length) break;
            esc = parser->text[parser->position];
            if (esc == L'u') {
                unsigned int i;
                for (i = 1; i <= 4; ++i) {
                    if (parser->position + i >= parser->length ||
                        !iswxdigit(parser->text[parser->position + i])) {
                        wcscpy(parser->error, L"Invalid Unicode escape in JSON string");
                        return FALSE;
                    }
                }
                parser->position += 5;
                continue;
            }
            if (esc != L'"' && esc != L'\\' && esc != L'/' &&
                esc != L'b' && esc != L'f' && esc != L'n' &&
                esc != L'r' && esc != L't') {
                wcscpy(parser->error, L"Invalid escape in JSON string");
                return FALSE;
            }
        }
        ++parser->position;
    }
    wcscpy(parser->error, L"Unterminated JSON string");
    return FALSE;
}

static BOOL parse_value(JSON_PARSER *parser, int parent, int *out_index);

static BOOL parse_object(JSON_PARSER *parser, int parent, int *out_index)
{
    int object, child;
    object = new_token(parser, JT_OBJECT, (int)parser->position, parent);
    if (object < 0) return FALSE;
    ++parser->position;
    skip_space(parser);
    if (parser->position < parser->length && parser->text[parser->position] == L'}') {
        parser->tokens[object].end = (int)++parser->position;
        *out_index = object;
        return TRUE;
    }
    for (;;) {
        if (parser->position >= parser->length || parser->text[parser->position] != L'"') {
            wcscpy(parser->error, L"Expected a property name in JSON object");
            return FALSE;
        }
        if (!parse_string_token(parser, object, &child)) return FALSE;
        skip_space(parser);
        if (parser->position >= parser->length || parser->text[parser->position] != L':') {
            wcscpy(parser->error, L"Expected ':' after JSON property name");
            return FALSE;
        }
        ++parser->position;
        skip_space(parser);
        if (!parse_value(parser, object, &child)) return FALSE;
        skip_space(parser);
        if (parser->position >= parser->length) break;
        if (parser->text[parser->position] == L'}') {
            parser->tokens[object].end = (int)++parser->position;
            *out_index = object;
            return TRUE;
        }
        if (parser->text[parser->position] != L',') {
            wcscpy(parser->error, L"Expected ',' or '}' in JSON object");
            return FALSE;
        }
        ++parser->position;
        skip_space(parser);
    }
    wcscpy(parser->error, L"Unterminated JSON object");
    return FALSE;
}

static BOOL parse_array(JSON_PARSER *parser, int parent, int *out_index)
{
    int array, child;
    array = new_token(parser, JT_ARRAY, (int)parser->position, parent);
    if (array < 0) return FALSE;
    ++parser->position;
    skip_space(parser);
    if (parser->position < parser->length && parser->text[parser->position] == L']') {
        parser->tokens[array].end = (int)++parser->position;
        *out_index = array;
        return TRUE;
    }
    for (;;) {
        if (!parse_value(parser, array, &child)) return FALSE;
        skip_space(parser);
        if (parser->position >= parser->length) break;
        if (parser->text[parser->position] == L']') {
            parser->tokens[array].end = (int)++parser->position;
            *out_index = array;
            return TRUE;
        }
        if (parser->text[parser->position] != L',') {
            wcscpy(parser->error, L"Expected ',' or ']' in JSON array");
            return FALSE;
        }
        ++parser->position;
        skip_space(parser);
    }
    wcscpy(parser->error, L"Unterminated JSON array");
    return FALSE;
}

static BOOL parse_value(JSON_PARSER *parser, int parent, int *out_index)
{
    int token, start;
    WCHAR ch;
    skip_space(parser);
    if (parser->position >= parser->length) {
        wcscpy(parser->error, L"Unexpected end of JSON document");
        return FALSE;
    }
    ch = parser->text[parser->position];
    if (ch == L'{') return parse_object(parser, parent, out_index);
    if (ch == L'[') return parse_array(parser, parent, out_index);
    if (ch == L'"') return parse_string_token(parser, parent, out_index);
    start = (int)parser->position;
    while (parser->position < parser->length) {
        ch = parser->text[parser->position];
        if (ch == L',' || ch == L']' || ch == L'}' || iswspace(ch)) break;
        ++parser->position;
    }
    if ((int)parser->position == start) {
        wcscpy(parser->error, L"Invalid JSON value");
        return FALSE;
    }
    token = new_token(parser, JT_PRIMITIVE, start, parent);
    if (token < 0) return FALSE;
    parser->tokens[token].end = (int)parser->position;
    *out_index = token;
    return TRUE;
}

static int next_token(const JSON_PARSER *parser, int index)
{
    int next = index + 1;
    while (next < parser->count && parser->tokens[next].depth > parser->tokens[index].depth)
        ++next;
    return next;
}

static BOOL decode_string(const JSON_PARSER *parser, int token_index, WCHAR *output, size_t cch)
{
    const JSON_TOKEN *token;
    size_t i = 0, out = 0;
    if (token_index < 0 || token_index >= parser->count ||
        parser->tokens[token_index].type != JT_STRING || !output || !cch)
        return FALSE;
    token = &parser->tokens[token_index];
    while (i < (size_t)(token->end - token->start)) {
        WCHAR ch = parser->text[token->start + i++];
        if (ch == L'\\') {
            WCHAR esc = parser->text[token->start + i++];
            switch (esc) {
            case L'"': ch = L'"'; break;
            case L'\\': ch = L'\\'; break;
            case L'/': ch = L'/'; break;
            case L'b': ch = L'\b'; break;
            case L'f': ch = L'\f'; break;
            case L'n': ch = L'\n'; break;
            case L'r': ch = L'\r'; break;
            case L't': ch = L'\t'; break;
            case L'u': {
                unsigned int value = 0, j;
                for (j = 0; j < 4; ++j) {
                    WCHAR digit = parser->text[token->start + i++];
                    value <<= 4;
                    if (digit >= L'0' && digit <= L'9') value |= digit - L'0';
                    else if (digit >= L'a' && digit <= L'f') value |= digit - L'a' + 10;
                    else if (digit >= L'A' && digit <= L'F') value |= digit - L'A' + 10;
                    else return FALSE;
                }
                ch = (WCHAR)value;
                break;
            }
            default: return FALSE;
            }
        }
        if (out + 1 >= cch) return FALSE;
        if (ch == 0) return FALSE;
        output[out++] = ch;
    }
    {
        size_t j;
        for (j = 0; j < out; ++j) {
            if (output[j] >= 0xD800 && output[j] <= 0xDBFF) {
                if (j + 1 >= out || output[j + 1] < 0xDC00 || output[j + 1] > 0xDFFF)
                    return FALSE;
                ++j;
            } else if (output[j] >= 0xDC00 && output[j] <= 0xDFFF) return FALSE;
        }
    }
    output[out] = 0;
    return TRUE;
}

static int object_find(const JSON_PARSER *parser, int object, LPCWSTR wanted)
{
    int key, value;
    WCHAR name[128];
    if (object < 0 || object >= parser->count || parser->tokens[object].type != JT_OBJECT)
        return -1;
    key = object + 1;
    while (key < parser->count && parser->tokens[key].parent == object) {
        value = key + 1;
        if (value >= parser->count || parser->tokens[value].parent != object) return -1;
        if (!decode_string(parser, key, name, _countof(name))) return -1;
        if (!wcscmp(name, wanted)) return value;
        key = next_token(parser, value);
    }
    return -1;
}

static BOOL object_has_only(const JSON_PARSER *parser, int object,
    const WCHAR *const *allowed, DWORD allowed_count)
{
    int key;
    WCHAR name[128];
    DWORD i;
    if (object < 0 || parser->tokens[object].type != JT_OBJECT) return FALSE;
    key = object + 1;
    while (key < parser->count && parser->tokens[key].parent == object) {
        BOOL found = FALSE;
        if (!decode_string(parser, key, name, _countof(name))) return FALSE;
        for (i = 0; i < allowed_count; ++i)
            if (!wcscmp(name, allowed[i])) { found = TRUE; break; }
        if (!found) return FALSE;
        {
            int prior = object + 1;
            WCHAR prior_name[128];
            while (prior < key) {
                if (!decode_string(parser, prior, prior_name, _countof(prior_name)) ||
                    !wcscmp(prior_name, name)) return FALSE;
                prior = next_token(parser, prior + 1);
            }
        }
        key = next_token(parser, key + 1);
    }
    return TRUE;
}

static BOOL token_uint32(const JSON_PARSER *parser, int index, DWORD *value)
{
    const JSON_TOKEN *token;
    ULONGLONG number = 0;
    int i;
    if (index < 0 || index >= parser->count || parser->tokens[index].type != JT_PRIMITIVE)
        return FALSE;
    token = &parser->tokens[index];
    if (token->start == token->end ||
        (token->end - token->start > 1 && parser->text[token->start] == L'0')) return FALSE;
    for (i = token->start; i < token->end; ++i) {
        WCHAR ch = parser->text[i];
        if (ch < L'0' || ch > L'9') return FALSE;
        {
            ULONGLONG digit = (ULONGLONG)(ch - L'0');
            if (number > (0xFFFFFFFFULL - digit) / 10ULL) return FALSE;
            number = number * 10ULL + digit;
        }
    }
    *value = (DWORD)number;
    return TRUE;
}

static BOOL parse_settings_object(const JSON_PARSER *parser, int object,
    SETTING *settings, DWORD *count, BOOL profile_settings)
{
    int key, value;
    WCHAR name[128], string_value[MAX_STRING_CHARS];
    DWORD number;
    BOOL is_string;
    if (object < 0 || parser->tokens[object].type != JT_OBJECT) return FALSE;
    *count = 0;
    key = object + 1;
    while (key < parser->count && parser->tokens[key].parent == object) {
        const FIELD_DEF *field;
        value = key + 1;
        if (value >= parser->count || parser->tokens[value].parent != object ||
            !decode_string(parser, key, name, _countof(name)))
            return FALSE;
        field = find_field(name);
        if (!field || (profile_settings && !profile_field_allowed(name))) {
            fwprintf(stderr, L"Unknown configuration field '%ls'.\n", name);
            return FALSE;
        }
        is_string = parser->tokens[value].type == JT_STRING;
        if (field->type == REG_SZ) {
            if (!is_string || !decode_string(parser, value, string_value, _countof(string_value))) {
                fwprintf(stderr, L"Field '%ls' must be a JSON string within its length limit.\n", name);
                return FALSE;
            }
            if (!add_setting(settings, count, name, TRUE, 0, string_value)) {
                fwprintf(stderr, L"Invalid or duplicate field '%ls'.\n", name);
                return FALSE;
            }
        } else {
            if (!_wcsicmp(name, L"WantedDrive")) {
                WCHAR drive[8];
                if (!decode_string(parser, value, drive, _countof(drive)) ||
                    wcslen(drive) != 1 || drive[0] < L'A' || drive[0] > L'Z') {
                    fwprintf(stderr, L"Field 'WantedDrive' must be a drive-letter string from A to Z.\n");
                    return FALSE;
                }
                number = (DWORD)drive[0];
            } else if (!token_uint32(parser, value, &number)) {
                fwprintf(stderr, L"Field '%ls' must be a 32-bit unsigned integer.\n", name);
                return FALSE;
            }
            if (!validate_number(name, number)) {
                fwprintf(stderr, L"Field '%ls' has an out-of-range value.\n", name);
                return FALSE;
            }
            if (!add_setting(settings, count, name, FALSE, number, NULL)) {
                fwprintf(stderr, L"Invalid or duplicate field '%ls'.\n", name);
                return FALSE;
            }
        }
        key = next_token(parser, value);
    }
    return TRUE;
}

static BOOL read_json_file(LPCWSTR path, WCHAR **text, size_t *length)
{
    HANDLE file;
    LARGE_INTEGER size;
    BYTE *bytes;
    DWORD read = 0;
    int chars;
    WCHAR *wide;
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        fwprintf(stderr, L"Cannot open '%ls' (Windows error %lu).\n", path, GetLastError());
        return FALSE;
    }
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 ||
        size.QuadPart > MAX_JSON_BYTES) {
        fwprintf(stderr, L"JSON input must be no larger than %lu bytes.\n", MAX_JSON_BYTES);
        CloseHandle(file);
        return FALSE;
    }
    bytes = (BYTE*)malloc((size_t)size.QuadPart + 1);
    if (!bytes) { CloseHandle(file); return FALSE; }
    if (size.QuadPart && (!ReadFile(file, bytes, (DWORD)size.QuadPart, &read, NULL) ||
        read != (DWORD)size.QuadPart)) {
        fwprintf(stderr, L"Cannot read JSON input (Windows error %lu).\n", GetLastError());
        free(bytes);
        CloseHandle(file);
        return FALSE;
    }
    CloseHandle(file);
    bytes[read] = 0;
    if (read >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF) {
        memmove(bytes, bytes + 3, read - 3);
        read -= 3;
        bytes[read] = 0;
    }
    chars = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (LPCCH)bytes, (int)read, NULL, 0);
    if (!chars && read) {
        fwprintf(stderr, L"Input is not valid UTF-8.\n");
        free(bytes);
        return FALSE;
    }
    wide = (WCHAR*)malloc(((size_t)chars + 1) * sizeof(WCHAR));
    if (!wide) { free(bytes); return FALSE; }
    if (chars && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
        (LPCCH)bytes, (int)read, wide, chars)) {
        free(bytes);
        free(wide);
        return FALSE;
    }
    wide[chars] = 0;
    free(bytes);
    *text = wide;
    *length = (size_t)chars;
    return TRUE;
}

static BOOL parse_config_file(LPCWSTR path, CONFIG *config)
{
    static const WCHAR *root_allowed[] = {L"format", L"version", L"defaults", L"profiles"};
    static const WCHAR *profile_allowed[] = {L"slot", L"settings"};
    WCHAR *text = NULL, format[64], slot_text[8];
    size_t length = 0;
    JSON_PARSER parser = {0};
    int root, format_token, version_token, defaults_token, profiles_token;
    int item, slot_token, settings_token;
    DWORD version;
    BOOL ok = FALSE;

    ZeroMemory(config, sizeof(*config));
    if (!read_json_file(path, &text, &length)) return FALSE;
    parser.text = text;
    parser.length = length;
    parser.capacity = MAX_TOKENS;
    parser.tokens = (JSON_TOKEN*)calloc(MAX_TOKENS, sizeof(JSON_TOKEN));
    if (!parser.tokens) { free(text); return FALSE; }

    if (!parse_value(&parser, -1, &root)) {
        fwprintf(stderr, L"JSON parse error: %ls.\n", parser.error);
        goto cleanup;
    }
    skip_space(&parser);
    if (parser.position != parser.length || root != 0 ||
        parser.tokens[root].type != JT_OBJECT) {
        fwprintf(stderr, L"JSON document must contain exactly one root object.\n");
        goto cleanup;
    }
    if (!object_has_only(&parser, root, root_allowed, _countof(root_allowed))) {
        fwprintf(stderr, L"Root object contains unknown or malformed properties.\n");
        goto cleanup;
    }
    format_token = object_find(&parser, root, L"format");
    version_token = object_find(&parser, root, L"version");
    defaults_token = object_find(&parser, root, L"defaults");
    profiles_token = object_find(&parser, root, L"profiles");
    if (format_token < 0 || !decode_string(&parser, format_token, format, _countof(format)) ||
        wcscmp(format, JSON_FORMAT) || !token_uint32(&parser, version_token, &version) ||
        version != JSON_VERSION || defaults_token < 0 || profiles_token < 0 ||
        parser.tokens[profiles_token].type != JT_ARRAY) {
        fwprintf(stderr, L"Unsupported AIM Toolkit JSON format or version.\n");
        goto cleanup;
    }
    if (!parse_settings_object(&parser, defaults_token, config->defaults, &config->default_count, FALSE)) {
        fwprintf(stderr, L"Invalid defaults object.\n");
        goto cleanup;
    }

    item = profiles_token + 1;
    while (item < parser.count && parser.tokens[item].parent == profiles_token) {
        PROFILE *profile;
        if (config->profile_count >= MAX_PROFILES ||
            parser.tokens[item].type != JT_OBJECT ||
            !object_has_only(&parser, item, profile_allowed, _countof(profile_allowed))) {
            fwprintf(stderr, L"Invalid profile entry.\n");
            goto cleanup;
        }
        slot_token = object_find(&parser, item, L"slot");
        settings_token = object_find(&parser, item, L"settings");
        if (slot_token < 0 || !decode_string(&parser, slot_token, slot_text, _countof(slot_text)) ||
            wcslen(slot_text) != 1 || !valid_slot(slot_text[0]) ||
            settings_token < 0 || parser.tokens[settings_token].type != JT_OBJECT) {
            fwprintf(stderr, L"Each profile needs a one-character A-Z or 0-9 slot and a settings object.\n");
            goto cleanup;
        }
        {
            DWORD i;
            for (i = 0; i < config->profile_count; ++i)
                if (config->profiles[i].slot == slot_text[0]) {
                    fwprintf(stderr, L"Duplicate profile slot '%lc'.\n", slot_text[0]);
                    goto cleanup;
                }
        }
        profile = &config->profiles[config->profile_count];
        profile->slot = slot_text[0];
        if (!parse_settings_object(&parser, settings_token, profile->settings, &profile->count, TRUE) ||
            !profile->count) {
            fwprintf(stderr, L"Invalid or empty settings for profile '%lc'.\n", profile->slot);
            goto cleanup;
        }
        ++config->profile_count;
        item = next_token(&parser, item);
    }
    if (!config->default_count && !config->profile_count) {
        fwprintf(stderr, L"Configuration contains no settings to import.\n");
        goto cleanup;
    }
    ok = TRUE;

cleanup:
    free(parser.tokens);
    free(text);
    return ok;
}

static BOOL write_status_json_stdout(LPCWSTR text);

static BOOL validate_config_file(LPCWSTR path, BOOL json_output)
{
    CONFIG *config = (CONFIG*)calloc(1, sizeof(CONFIG));
    BOOL valid, output_ok = TRUE;
    if (!config) return FALSE;
    valid = parse_config_file(path, config);
    if (json_output) {
        WBUF output = {0};
        wbuf_text(&output, L"{\"valid\":");
        wbuf_text(&output, valid ? L"true" : L"false");
        if (valid) {
            wbuf_text(&output, L",\"defaultSettings\":");
            wbuf_number(&output, config->default_count);
            wbuf_text(&output, L",\"profiles\":");
            wbuf_number(&output, config->profile_count);
        }
        wbuf_text(&output, L"}\n");
        if (output.failed) {
            fwprintf(stderr, L"Out of memory while building validation JSON.\n");
            output_ok = FALSE;
        } else if (!write_status_json_stdout(output.data)) {
            fwprintf(stderr, L"Failed writing validation JSON to standard output (Windows error %lu).\n",
                GetLastError());
            output_ok = FALSE;
        }
        free(output.data);
    } else if (valid) {
        wprintf(L"Valid AIM Toolkit configuration: %lu default setting(s), %lu profile(s).\n",
            config->default_count, config->profile_count);
    }
    free(config);
    return valid && output_ok;
}

static BOOL append_write_item(WRITE_ITEM *items, DWORD *count, LPCWSTR value_name,
    const SETTING *setting, HKEY key)
{
    WRITE_ITEM *item;
    DWORD old_size = 0, old_type = 0;
    LONG result;
    if (*count >= MAX_CHANGES) return FALSE;
    item = &items[*count];
    ZeroMemory(item, sizeof(*item));
    if (wcslen(value_name) >= _countof(item->name)) return FALSE;
    wcscpy(item->name, value_name);
    item->type = setting->type;
    if (setting->type == REG_DWORD) {
        item->new_size = sizeof(DWORD);
        item->new_data = (BYTE*)malloc(item->new_size);
        if (!item->new_data) return FALSE;
        CopyMemory(item->new_data, &setting->number, sizeof(DWORD));
    } else {
        size_t chars = wcslen(setting->string_value) + 1;
        item->new_size = (DWORD)(chars * sizeof(WCHAR));
        item->new_data = (BYTE*)malloc(item->new_size);
        if (!item->new_data) return FALSE;
        CopyMemory(item->new_data, setting->string_value, item->new_size);
    }

    result = RegQueryValueExW(key, value_name, NULL, &old_type, NULL, &old_size);
    if (result == ERROR_SUCCESS) {
        if (old_size > MAX_STRING_CHARS * sizeof(WCHAR)) {
            free(item->new_data);
            item->new_data = NULL;
            fwprintf(stderr, L"Existing registry value '%ls' is too large to back up safely.\n", value_name);
            return FALSE;
        }
        item->old_data = (BYTE*)malloc(old_size ? old_size : 1);
        if (!item->old_data) { free(item->new_data); item->new_data = NULL; return FALSE; }
        item->old_size = old_size;
        result = RegQueryValueExW(key, value_name, NULL, &item->old_type,
            item->old_data, &item->old_size);
        if (result != ERROR_SUCCESS) {
            free(item->new_data); item->new_data = NULL;
            free(item->old_data); item->old_data = NULL;
            return FALSE;
        }
        item->old_exists = TRUE;
    } else if (result == ERROR_FILE_NOT_FOUND) {
        item->old_exists = FALSE;
    } else {
        free(item->new_data);
        item->new_data = NULL;
        fwprintf(stderr, L"Cannot inspect existing registry value '%ls' (error %ld).\n", value_name, result);
        return FALSE;
    }
    ++(*count);
    return TRUE;
}

static void free_write_items(WRITE_ITEM *items, DWORD count)
{
    DWORD i;
    for (i = 0; i < count; ++i) {
        free(items[i].new_data);
        free(items[i].old_data);
    }
}

static BOOL import_config(LPCWSTR path)
{
    CONFIG *config = (CONFIG*)calloc(1, sizeof(CONFIG));
    WRITE_ITEM *items;
    DWORD count = 0, i, j, applied = 0;
    WCHAR name[96];
    HKEY key = NULL;
    LONG error;
    BOOL rollback_ok = TRUE;

    if (!config) return FALSE;
    if (!parse_config_file(path, config)) { free(config); return FALSE; }
    items = (WRITE_ITEM*)calloc(MAX_CHANGES, sizeof(WRITE_ITEM));
    if (!items) { free(config); return FALSE; }

    error = RegCreateKeyExW(HKEY_LOCAL_MACHINE, AIMTK_REG_PATH, 0, NULL,
        REG_OPTION_NON_VOLATILE, KEY_QUERY_VALUE | KEY_SET_VALUE, NULL, &key, NULL);
    if (error != ERROR_SUCCESS) {
        fwprintf(stderr, L"Cannot open configuration registry key (error %ld). Run from an elevated terminal.\n", error);
        free(items);
        free(config);
        return FALSE;
    }

    /* Snapshot every target value before the first write, so backup failures are harmless. */
    for (i = 0; i < config->default_count; ++i)
        if (!append_write_item(items, &count, config->defaults[i].name,
            &config->defaults[i], key)) goto backup_failed;
    for (i = 0; i < config->profile_count; ++i) {
        PROFILE *profile = &config->profiles[i];
        for (j = 0; j < profile->count; ++j) {
            _snwprintf(name, _countof(name), L"%lc_%ls", profile->slot, profile->settings[j].name);
            name[_countof(name) - 1] = 0;
            if (!append_write_item(items, &count, name, &profile->settings[j], key))
                goto backup_failed;
        }
    }

    for (applied = 0; applied < count; ++applied) {
        error = RegSetValueExW(key, items[applied].name, 0, items[applied].type,
            items[applied].new_data, items[applied].new_size);
        if (error != ERROR_SUCCESS) {
            fwprintf(stderr, L"Import failed at '%ls' (error %ld); rolling back earlier writes.\n",
                items[applied].name, error);
            break;
        }
    }
    if (applied != count) {
        while (applied > 0) {
            WRITE_ITEM *item = &items[--applied];
            LONG rollback_error = item->old_exists ?
                RegSetValueExW(key, item->name, 0, item->old_type, item->old_data, item->old_size) :
                RegDeleteValueW(key, item->name);
            if (rollback_error != ERROR_SUCCESS && rollback_error != ERROR_FILE_NOT_FOUND) {
                fwprintf(stderr, L"Rollback failed for '%ls' (error %ld).\n", item->name, rollback_error);
                rollback_ok = FALSE;
            }
        }
        if (!rollback_ok)
            fwprintf(stderr, L"WARNING: registry rollback was incomplete; inspect HKLM\\%ls.\n", AIMTK_REG_PATH);
        free_write_items(items, count);
        free(items);
        RegCloseKey(key);
        free(config);
        return FALSE;
    }

    error = RegFlushKey(key);
    if (error != ERROR_SUCCESS)
        fwprintf(stderr, L"Warning: registry accepted the import but flush returned error %ld.\n", error);
    wprintf(L"Imported %lu setting(s) across defaults and %lu profile(s). Unspecified values were retained.\n",
        count, config->profile_count);
    free_write_items(items, count);
    free(items);
    RegCloseKey(key);
    free(config);
    return TRUE;

backup_failed:
    fwprintf(stderr, L"Could not prepare a safe import backup. No registry values were changed.\n");
    free_write_items(items, count);
    free(items);
    RegCloseKey(key);
    free(config);
    return FALSE;
}

static BOOL read_live_telemetry(LPCWSTR mount_point,
    AIMTK_RAMDISK_TELEMETRY *snapshot, DWORD *error_out)
{
    WCHAR mapping_name[64];
    HANDLE mapping = NULL;
    const AIMTK_RAMDISK_TELEMETRY *view = NULL;
    LONG before, after;
    DWORD error = ERROR_SUCCESS;
    int attempt;
    BOOL stable = FALSE;

    if (!mount_point || !mount_point[0] || wcslen(mount_point) >= MAX_PATH || !snapshot) {
        error = ERROR_INVALID_PARAMETER;
        goto cleanup;
    }

    AimtkTelemetryMappingName(mount_point, mapping_name, _countof(mapping_name));
    mapping = OpenFileMappingW(FILE_MAP_READ, FALSE, mapping_name);
    if (!mapping) {
        error = GetLastError();
        goto cleanup;
    }

    view = (const AIMTK_RAMDISK_TELEMETRY*)MapViewOfFile(
        mapping, FILE_MAP_READ, 0, 0, sizeof(*snapshot));
    if (!view) {
        error = GetLastError();
        goto cleanup;
    }

    /* Read the same seqlock snapshot contract used by RamDiskUI. */
    for (attempt = 0; attempt < 8; ++attempt) {
        before = view->sequence;
        if (before & 1) continue;
        MemoryBarrier();
        CopyMemory(snapshot, (const void*)view, sizeof(*snapshot));
        MemoryBarrier();
        after = view->sequence;
        if (before != after || (after & 1)) continue;
        if (snapshot->magic != AIMTK_TELEMETRY_MAGIC ||
            snapshot->version != AIMTK_TELEMETRY_VERSION ||
            snapshot->struct_size < sizeof(*snapshot)) {
            error = ERROR_REVISION_MISMATCH;
            goto cleanup;
        }
        stable = TRUE;
        break;
    }

    if (!stable) error = ERROR_RETRY;

cleanup:
    if (view) UnmapViewOfFile(view);
    if (mapping) CloseHandle(mapping);
    if (error_out) *error_out = error;
    return stable;
}

static int read_typed_registry_value(HKEY key, LPCWSTR value_name,
    DWORD expected_type, void *value, DWORD expected_size, DWORD *error_out)
{
    DWORD type = 0;
    DWORD size = expected_size;
    LONG error;

    error = RegQueryValueExW(key, value_name, NULL, &type, (BYTE*)value, &size);
    if (error == ERROR_FILE_NOT_FOUND)
        return 0;
    if (error != ERROR_SUCCESS) {
        if (error_out) *error_out = (DWORD)error;
        return -1;
    }
    if (type != expected_type || size != expected_size) {
        if (error_out) *error_out = ERROR_INVALID_DATA;
        return -1;
    }
    return 1;
}

static BOOL make_sync_registry_value_name(WCHAR slot, WCHAR wanted_drive,
    LPCWSTR suffix, LPWSTR value_name, size_t value_name_chars)
{
    size_t suffix_length;
    if (!valid_slot(slot) || !suffix || !suffix[0] || !value_name ||
        value_name_chars < 3)
        return FALSE;

    suffix_length = wcslen(suffix);
    if (slot >= L'A' && slot <= L'Z' && slot == wanted_drive) {
        if (suffix_length >= value_name_chars)
            return FALSE;
        CopyMemory(value_name, suffix, (suffix_length + 1) * sizeof(WCHAR));
    } else {
        if (suffix_length + 2 >= value_name_chars)
            return FALSE;
        value_name[0] = slot;
        value_name[1] = L'_';
        CopyMemory(value_name + 2, suffix, (suffix_length + 1) * sizeof(WCHAR));
    }
    return TRUE;
}

static int read_profile_sync_value(HKEY key, WCHAR slot, WCHAR wanted_drive,
    LPCWSTR suffix, DWORD type, void *value, DWORD size, DWORD *error_out)
{
    WCHAR value_name[64];
    if (!make_sync_registry_value_name(slot, wanted_drive, suffix,
            value_name, _countof(value_name))) {
        if (error_out) *error_out = ERROR_INVALID_PARAMETER;
        return -1;
    }
    return read_typed_registry_value(key, value_name, type, value, size, error_out);
}

static BOOL read_sync_status_snapshot(HKEY key, WCHAR slot, WCHAR wanted_drive,
    SYNC_STATUS_SNAPSHOT *snapshot)
{
    int result, attempt;
    DWORD error = ERROR_SUCCESS;
    BOOL has_generation;

    if (!key || !snapshot)
        return FALSE;

    for (attempt = 0; attempt < 8; ++attempt) {
        DWORD generation_before = 0, generation_after = 0;
        ZeroMemory(snapshot, sizeof(*snapshot));

        result = read_profile_sync_value(key, slot, wanted_drive,
            L"SyncGeneration", REG_DWORD, &generation_before,
            sizeof(generation_before), &error);
        if (result < 0)
            goto failed;
        has_generation = result > 0;
        if (has_generation && (generation_before & 1))
            continue;

        snapshot->generation = generation_before;
        result = read_profile_sync_value(key, slot, wanted_drive,
            L"SyncStatus", REG_DWORD, &snapshot->status,
            sizeof(snapshot->status), &error);
        if (result < 0)
            goto failed;

        if (result == 0) {
            if (!has_generation)
                return TRUE; /* Legacy profile with no recorded sync. */
        } else {
            snapshot->available = TRUE;
#define READ_SYNC_FIELD(suffix, value_type, member) \
    do { \
        result = read_profile_sync_value(key, slot, wanted_drive, suffix, value_type, \
            &snapshot->member, sizeof(snapshot->member), &error); \
        if (result < 0) goto failed; \
        if (result == 0 && has_generation) { \
            error = ERROR_INVALID_DATA; \
            goto failed; \
        } \
    } while (0)

            READ_SYNC_FIELD(L"SyncInterrupted", REG_DWORD, interrupted);
            READ_SYNC_FIELD(L"SyncLastError", REG_DWORD, last_error);
            READ_SYNC_FIELD(L"SyncErrorCount", REG_DWORD, error_count);
            READ_SYNC_FIELD(L"SyncLastAttempt", REG_QWORD, last_attempt);
            READ_SYNC_FIELD(L"SyncLastDurationMs", REG_QWORD, last_duration_ms);
            READ_SYNC_FIELD(L"SyncFilesCopied", REG_QWORD, files_copied);
            READ_SYNC_FIELD(L"SyncBytesCopied", REG_QWORD, bytes_copied);
            READ_SYNC_FIELD(L"SyncFilesDeleted", REG_QWORD, files_deleted);
#undef READ_SYNC_FIELD

            /* No successful run may have occurred yet, so this one value is optional. */
            result = read_profile_sync_value(key, slot, wanted_drive,
                L"SyncLastSuccess", REG_QWORD, &snapshot->last_success,
                sizeof(snapshot->last_success), &error);
            if (result < 0)
                goto failed;
        }

        if (!has_generation) {
            snapshot->snapshot_consistent = FALSE; /* Pre-generation legacy record. */
            return TRUE;
        }

        result = read_profile_sync_value(key, slot, wanted_drive,
            L"SyncGeneration", REG_DWORD, &generation_after,
            sizeof(generation_after), &error);
        if (result < 0)
            goto failed;
        if (result == 0 || generation_before != generation_after ||
            (generation_after & 1))
            continue;

        snapshot->snapshot_consistent = TRUE;
        return TRUE;
    }

    error = ERROR_RETRY;

failed:
    snapshot->available = FALSE;
    snapshot->snapshot_consistent = FALSE;
    snapshot->windows_error = error ? error : ERROR_INVALID_DATA;
    return FALSE;
}

static WCHAR configured_wanted_drive(const CONFIG *config)
{
    DWORD i;
    if (config) {
        for (i = 0; i < config->default_count; ++i) {
            const SETTING *setting = &config->defaults[i];
            if (!_wcsicmp(setting->name, L"WantedDrive") &&
                setting->number >= L'A' && setting->number <= L'Z')
                return (WCHAR)setting->number;
        }
    }
    return L'R'; /* Same fallback used by the synchronization service. */
}

static LPCWSTR telemetry_state_name(DWORD state)
{
    switch (state) {
    case AIMTK_TELEMETRY_STATE_INITIALIZING: return L"initializing";
    case AIMTK_TELEMETRY_STATE_RUNNING: return L"running";
    case AIMTK_TELEMETRY_STATE_FAILED: return L"failed";
    default: return L"unknown";
    }
}

static LPCWSTR telemetry_allocation_name(DWORD method)
{
    switch (method) {
    case 1: return L"AWE physical";
    case 2: return L"large pages";
    default: return L"virtual memory";
    }
}

static LPCWSTR telemetry_reclamation_name(DWORD method)
{
    switch (method) {
    case 1: return L"TRIM / UNMAP";
    case 2: return L"background cleanup";
    default: return L"none";
    }
}

static void wbuf_u64(WBUF *buffer, ULONGLONG value)
{
    WCHAR number[32];
    _snwprintf(number, _countof(number) - 1, L"%llu", (unsigned long long)value);
    number[_countof(number) - 1] = 0;
    wbuf_text(buffer, number);
}

static void wbuf_percent(WBUF *buffer, ULONGLONG part, ULONGLONG total)
{
    WCHAR number[32];
    double percent;
    if (!total) {
        wbuf_text(buffer, L"null");
        return;
    }
    percent = ((double)part * 100.0) / (double)total;
    _snwprintf(number, _countof(number) - 1, L"%.2f", percent);
    number[_countof(number) - 1] = 0;
    wbuf_text(buffer, number);
}

static BOOL format_filetime_utc(ULONGLONG filetime_value,
    LPWSTR output, size_t output_chars)
{
    ULARGE_INTEGER value;
    FILETIME filetime;
    SYSTEMTIME system_time;

    if (!filetime_value || !output || output_chars < 25)
        return FALSE;
    value.QuadPart = filetime_value;
    filetime.dwLowDateTime = value.LowPart;
    filetime.dwHighDateTime = value.HighPart;
    if (!FileTimeToSystemTime(&filetime, &system_time))
        return FALSE;

    _snwprintf(output, output_chars - 1,
        L"%04u-%02u-%02uT%02u:%02u:%02u.%03uZ",
        (unsigned)system_time.wYear, (unsigned)system_time.wMonth,
        (unsigned)system_time.wDay, (unsigned)system_time.wHour,
        (unsigned)system_time.wMinute, (unsigned)system_time.wSecond,
        (unsigned)system_time.wMilliseconds);
    output[output_chars - 1] = 0;
    return output[0] != 0;
}

static void wbuf_filetime_utc(WBUF *buffer, ULONGLONG filetime_value)
{
    WCHAR text[40];
    if (!format_filetime_utc(filetime_value, text, _countof(text)))
        wbuf_text(buffer, L"null");
    else
        wbuf_json_string(buffer, text);
}

static LPCWSTR sync_status_name(DWORD status)
{
    switch (status) {
    case 1: return L"running";
    case 2: return L"successful";
    case 3: return L"failed";
    default: return L"unknown";
    }
}

static void wbuf_sync_status(WBUF *buffer, const SYNC_STATUS_SNAPSHOT *snapshot)
{
    BOOL available = snapshot && snapshot->available && !snapshot->windows_error;
    wbuf_text(buffer, L",\n  \"synchronization\": {\n    \"available\": ");
    wbuf_text(buffer, available ? L"true" : L"false");
    wbuf_text(buffer, L",\n    \"snapshotConsistent\": ");
    wbuf_text(buffer, snapshot && snapshot->snapshot_consistent ? L"true" : L"false");
    wbuf_text(buffer, L",\n    \"generation\": ");
    if (snapshot && snapshot->snapshot_consistent)
        wbuf_number(buffer, snapshot->generation);
    else
        wbuf_text(buffer, L"null");
    wbuf_text(buffer, L",\n    \"windowsError\": ");
    if (snapshot && snapshot->windows_error)
        wbuf_number(buffer, snapshot->windows_error);
    else
        wbuf_text(buffer, L"null");
    wbuf_text(buffer, L",\n    \"status\": ");
    if (available)
        wbuf_json_string(buffer, sync_status_name(snapshot->status));
    else
        wbuf_text(buffer, L"null");
    wbuf_text(buffer, L",\n    \"interrupted\": ");
    if (available)
        wbuf_text(buffer, snapshot->interrupted ? L"true" : L"false");
    else
        wbuf_text(buffer, L"null");
    wbuf_text(buffer, L",\n    \"lastError\": ");
    if (available) wbuf_number(buffer, snapshot->last_error);
    else wbuf_text(buffer, L"null");
    wbuf_text(buffer, L",\n    \"errorCount\": ");
    if (available) wbuf_number(buffer, snapshot->error_count);
    else wbuf_text(buffer, L"null");
    wbuf_text(buffer, L",\n    \"lastAttemptUtc\": ");
    if (available) wbuf_filetime_utc(buffer, snapshot->last_attempt);
    else wbuf_text(buffer, L"null");
    wbuf_text(buffer, L",\n    \"lastSuccessUtc\": ");
    if (available) wbuf_filetime_utc(buffer, snapshot->last_success);
    else wbuf_text(buffer, L"null");
    wbuf_text(buffer, L",\n    \"lastDurationMs\": ");
    if (available) wbuf_u64(buffer, snapshot->last_duration_ms);
    else wbuf_text(buffer, L"null");
    wbuf_text(buffer, L",\n    \"filesCopied\": ");
    if (available) wbuf_u64(buffer, snapshot->files_copied);
    else wbuf_text(buffer, L"null");
    wbuf_text(buffer, L",\n    \"bytesCopied\": ");
    if (available) wbuf_u64(buffer, snapshot->bytes_copied);
    else wbuf_text(buffer, L"null");
    wbuf_text(buffer, L",\n    \"filesDeleted\": ");
    if (available) wbuf_u64(buffer, snapshot->files_deleted);
    else wbuf_text(buffer, L"null");
    wbuf_text(buffer, L"\n  }");
}

static void print_sync_timestamp(LPCWSTR label, ULONGLONG filetime_value)
{
    WCHAR text[40];
    if (format_filetime_utc(filetime_value, text, _countof(text)))
        wprintf(L"%ls: %ls\n", label, text);
}

static void print_sync_status_human(const SYNC_STATUS_SNAPSHOT *snapshot)
{
    if (!snapshot || snapshot->windows_error) {
        wprintf(L"Synchronization status: unavailable (Windows error %lu)\n",
            snapshot ? snapshot->windows_error : ERROR_INVALID_DATA);
        return;
    }
    if (!snapshot->available) {
        wprintf(L"Synchronization status: no attempt recorded\n");
        return;
    }

    wprintf(L"Synchronization status: %ls%s | Last error: %lu | Error count: %lu\n",
        sync_status_name(snapshot->status),
        snapshot->interrupted ? L" (previous attempt interrupted)" : L"",
        snapshot->last_error, snapshot->error_count);
    wprintf(L"  Snapshot: %ls",
        snapshot->snapshot_consistent ? L"consistent" : L"legacy / unverified");
    if (snapshot->snapshot_consistent)
        wprintf(L" (generation %lu)", snapshot->generation);
    wprintf(L"\n");
    print_sync_timestamp(L"  Last attempt (UTC)", snapshot->last_attempt);
    print_sync_timestamp(L"  Last success (UTC)", snapshot->last_success);
    wprintf(L"  Last run: %llu ms | %llu files copied | %llu bytes copied | %llu entries deleted\n",
        (unsigned long long)snapshot->last_duration_ms,
        (unsigned long long)snapshot->files_copied,
        (unsigned long long)snapshot->bytes_copied,
        (unsigned long long)snapshot->files_deleted);
}

static BOOL WINAPI watch_console_control_handler(DWORD control_type)
{
    if (control_type == CTRL_C_EVENT || control_type == CTRL_BREAK_EVENT) {
        InterlockedExchange(&g_watch_stop_requested, 1);
        return TRUE;
    }
    return FALSE;
}

static ULONGLONG current_filetime_utc(void)
{
    FILETIME filetime;
    ULARGE_INTEGER value;
    GetSystemTimeAsFileTime(&filetime);
    value.LowPart = filetime.dwLowDateTime;
    value.HighPart = filetime.dwHighDateTime;
    return value.QuadPart;
}

static BOOL parse_watch_interval(LPCWSTR text, DWORD *interval_out)
{
    DWORD value = 0;
    const WCHAR *cursor;
    if (!text || !text[0] || !interval_out)
        return FALSE;
    for (cursor = text; *cursor; ++cursor) {
        DWORD digit;
        if (*cursor < L'0' || *cursor > L'9')
            return FALSE;
        digit = (DWORD)(*cursor - L'0');
        if (value > (WATCH_MAX_INTERVAL_MS - digit) / 10)
            return FALSE;
        value = value * 10 + digit;
    }
    if (value < WATCH_MIN_INTERVAL_MS || value > WATCH_MAX_INTERVAL_MS)
        return FALSE;
    *interval_out = value;
    return TRUE;
}

static BOOL write_status_json_stdout(LPCWSTR text)
{
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD console_mode, written;
    size_t chars;
    int byte_count;
    char *utf8;
    size_t offset = 0;
    BOOL result = FALSE;

    if (!text || output == NULL || output == INVALID_HANDLE_VALUE)
        return FALSE;

    chars = wcslen(text);
    if (GetConsoleMode(output, &console_mode)) {
        while (offset < chars) {
            DWORD chunk = (DWORD)((chars - offset) > 0x7FFFFFFFUL ?
                0x7FFFFFFFUL : (chars - offset));
            if (!WriteConsoleW(output, text + offset, chunk, &written, NULL) ||
                !written)
                return FALSE;
            offset += written;
        }
        return TRUE;
    }

    if (chars > INT_MAX) return FALSE;
    byte_count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
        text, (int)chars, NULL, 0, NULL, NULL);
    if (!byte_count) return FALSE;
    utf8 = (char*)malloc((size_t)byte_count);
    if (!utf8) return FALSE;
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
            text, (int)chars, utf8, byte_count, NULL, NULL))
        goto cleanup;

    while (offset < (size_t)byte_count) {
        DWORD chunk = (DWORD)((size_t)byte_count - offset);
        if (!WriteFile(output, utf8 + offset, chunk, &written, NULL) || !written)
            goto cleanup;
        offset += written;
    }
    result = TRUE;

cleanup:
    free(utf8);
    return result;
}

static void wbuf_compact_json(WBUF *buffer)
{
    size_t read_index, write_index = 0;
    BOOL in_string = FALSE, escaped = FALSE;
    if (!buffer || !buffer->data) return;

    for (read_index = 0; read_index < buffer->length; ++read_index) {
        WCHAR ch = buffer->data[read_index];
        if (in_string) {
            buffer->data[write_index++] = ch;
            if (escaped) escaped = FALSE;
            else if (ch == L'\\') escaped = TRUE;
            else if (ch == L'"') in_string = FALSE;
        } else if (ch == L'"') {
            in_string = TRUE;
            buffer->data[write_index++] = ch;
        } else if (ch != L' ' && ch != L'\t' && ch != L'\r' && ch != L'\n') {
            buffer->data[write_index++] = ch;
        }
    }

    buffer->length = write_index;
    buffer->data[write_index] = 0;
}

static BOOL print_live_status_json(LPCWSTR mount_point,
    const AIMTK_RAMDISK_TELEMETRY *snapshot, ULONGLONG age_ms,
    BOOL compact, WCHAR profile_slot, const SYNC_STATUS_SNAPSHOT *sync_status,
    ULONGLONG observed_at_utc)
{
    WBUF output = {0};
    ULONGLONG system_available = snapshot->system_available_bytes;
    ULONGLONG system_used;
    if (system_available > snapshot->system_total_bytes)
        system_available = snapshot->system_total_bytes;
    system_used = snapshot->system_total_bytes - system_available;

    wbuf_text(&output, L"{\n  \"mountPoint\": ");
    wbuf_json_string(&output, mount_point);
    if (observed_at_utc) {
        wbuf_text(&output, L",\n  \"observedAtUtc\": ");
        wbuf_filetime_utc(&output, observed_at_utc);
    }
    if (profile_slot) {
        WCHAR slot_text[2] = {profile_slot, 0};
        wbuf_text(&output, L",\n  \"profileSlot\": ");
        wbuf_json_string(&output, slot_text);
    }
    wbuf_text(&output, L",\n  \"telemetryAvailable\": true");
    wbuf_text(&output, L",\n  \"state\": ");
    wbuf_json_string(&output, telemetry_state_name(snapshot->state));
    wbuf_text(&output, L",\n  \"processId\": ");
    wbuf_number(&output, snapshot->process_id);
    wbuf_text(&output, L",\n  \"sampleAgeMs\": ");
    wbuf_u64(&output, age_ms);
    wbuf_text(&output, L",\n  \"telemetryStale\": ");
    wbuf_text(&output, age_ms > 2500 ? L"true" : L"false");
    wbuf_text(&output, L",\n  \"diskCapacityBytes\": ");
    wbuf_u64(&output, snapshot->disk_size_bytes);
    wbuf_text(&output, L",\n  \"allocatedBackingBytes\": ");
    wbuf_u64(&output, snapshot->allocated_bytes);
    wbuf_text(&output, L",\n  \"backingUtilizationPercent\": ");
    wbuf_percent(&output, snapshot->allocated_bytes, snapshot->disk_size_bytes);
    wbuf_text(&output, L",\n  \"systemTotalBytes\": ");
    wbuf_u64(&output, snapshot->system_total_bytes);
    wbuf_text(&output, L",\n  \"systemAvailableBytes\": ");
    wbuf_u64(&output, snapshot->system_available_bytes);
    wbuf_text(&output, L",\n  \"systemUsedBytes\": ");
    wbuf_u64(&output, system_used);
    wbuf_text(&output, L",\n  \"systemUsedPercent\": ");
    wbuf_percent(&output, system_used, snapshot->system_total_bytes);
    wbuf_text(&output, L",\n  \"sessionReadBytes\": ");
    wbuf_u64(&output, snapshot->read_bytes_total);
    wbuf_text(&output, L",\n  \"sessionWriteBytes\": ");
    wbuf_u64(&output, snapshot->write_bytes_total);
    wbuf_text(&output, L",\n  \"trimReleasedBytes\": ");
    wbuf_u64(&output, snapshot->trim_reclaimed_bytes);
    wbuf_text(&output, L",\n  \"zeroWriteReleasedBytes\": ");
    wbuf_u64(&output, snapshot->other_released_bytes);
    wbuf_text(&output, L",\n  \"allocationFailures\": ");
    wbuf_u64(&output, snapshot->allocation_failures);
    wbuf_text(&output, L",\n  \"lowMemoryWarnings\": ");
    wbuf_u64(&output, snapshot->low_memory_warnings);
    wbuf_text(&output, L",\n  \"allocationMethod\": ");
    wbuf_json_string(&output, telemetry_allocation_name(snapshot->allocation_method));
    wbuf_text(&output, L",\n  \"reclamationMethod\": ");
    wbuf_json_string(&output, telemetry_reclamation_name(snapshot->reclamation_method));
    wbuf_text(&output, L",\n  \"lifetimeStatsAvailable\": ");
    wbuf_text(&output, snapshot->lifetime_stats_available ? L"true" : L"false");
    wbuf_text(&output, L",\n  \"lifetimeReadBytes\": ");
    if (snapshot->lifetime_stats_available) wbuf_u64(&output, snapshot->lifetime_read_bytes);
    else wbuf_text(&output, L"null");
    wbuf_text(&output, L",\n  \"lifetimeWriteBytes\": ");
    if (snapshot->lifetime_stats_available) wbuf_u64(&output, snapshot->lifetime_write_bytes);
    else wbuf_text(&output, L"null");
    wbuf_text(&output, L",\n  \"lifetimePeakAllocatedBytes\": ");
    if (snapshot->lifetime_stats_available) wbuf_u64(&output, snapshot->lifetime_peak_allocated_bytes);
    else wbuf_text(&output, L"null");
    wbuf_text(&output, L",\n  \"lifetimeMaxReadBytesPerSec\": ");
    if (snapshot->lifetime_stats_available) wbuf_u64(&output, snapshot->lifetime_max_read_bytes_per_sec);
    else wbuf_text(&output, L"null");
    wbuf_text(&output, L",\n  \"lifetimeMaxWriteBytesPerSec\": ");
    if (snapshot->lifetime_stats_available) wbuf_u64(&output, snapshot->lifetime_max_write_bytes_per_sec);
    else wbuf_text(&output, L"null");
    if (sync_status)
        wbuf_sync_status(&output, sync_status);
    wbuf_text(&output, L"\n}\n");

    if (compact) {
        wbuf_compact_json(&output);
        wbuf_char(&output, L'\n');
    }
    if (output.failed || !output.data) {
        fwprintf(stderr, L"Out of memory while building telemetry JSON.\n");
        free(output.data);
        return FALSE;
    }
    if (!write_status_json_stdout(output.data)) {
        fwprintf(stderr, L"Failed writing UTF-8 status JSON to standard output (Windows error %lu).\n",
            GetLastError());
        free(output.data);
        return FALSE;
    }
    free(output.data);
    return TRUE;
}

static BOOL print_live_status_human(LPCWSTR mount_point,
    const AIMTK_RAMDISK_TELEMETRY *snapshot, ULONGLONG age_ms)
{
    ULONGLONG system_available = snapshot->system_available_bytes;
    ULONGLONG system_used;
    if (system_available > snapshot->system_total_bytes)
        system_available = snapshot->system_total_bytes;
    system_used = snapshot->system_total_bytes - system_available;

    wprintf(L"Mount point: %ls\n", mount_point);
    wprintf(L"State: %ls\n", telemetry_state_name(snapshot->state));
    wprintf(L"RamDyn process ID: %lu\n", snapshot->process_id);
    wprintf(L"Telemetry sample age: %llu ms%s\n", (unsigned long long)age_ms,
        age_ms > 2500 ? L" (stale)" : L"");
    wprintf(L"Disk capacity: %llu bytes\n", (unsigned long long)snapshot->disk_size_bytes);
    wprintf(L"Allocated backing: %llu bytes", (unsigned long long)snapshot->allocated_bytes);
    if (snapshot->disk_size_bytes)
        wprintf(L" (%.2f%%)", ((double)snapshot->allocated_bytes * 100.0) /
            (double)snapshot->disk_size_bytes);
    wprintf(L"\n");
    wprintf(L"System RAM: %llu used / %llu total bytes; %llu available bytes",
        (unsigned long long)system_used,
        (unsigned long long)snapshot->system_total_bytes,
        (unsigned long long)snapshot->system_available_bytes);
    if (snapshot->system_total_bytes)
        wprintf(L" (%.2f%% used)", ((double)system_used * 100.0) /
            (double)snapshot->system_total_bytes);
    wprintf(L"\n");
    wprintf(L"Session I/O: %llu read / %llu written bytes\n",
        (unsigned long long)snapshot->read_bytes_total,
        (unsigned long long)snapshot->write_bytes_total);
    wprintf(L"Memory released: %llu TRIM/UNMAP / %llu zero-write bytes\n",
        (unsigned long long)snapshot->trim_reclaimed_bytes,
        (unsigned long long)snapshot->other_released_bytes);
    wprintf(L"Allocation failures: %llu; low-memory warnings: %llu\n",
        (unsigned long long)snapshot->allocation_failures,
        (unsigned long long)snapshot->low_memory_warnings);
    wprintf(L"Allocation method: %ls; reclamation method: %ls\n",
        telemetry_allocation_name(snapshot->allocation_method),
        telemetry_reclamation_name(snapshot->reclamation_method));
    if (snapshot->lifetime_stats_available) {
        wprintf(L"Lifetime I/O: %llu read / %llu written bytes\n",
            (unsigned long long)snapshot->lifetime_read_bytes,
            (unsigned long long)snapshot->lifetime_write_bytes);
        wprintf(L"Lifetime peak backing: %llu bytes\n",
            (unsigned long long)snapshot->lifetime_peak_allocated_bytes);
        wprintf(L"Lifetime max throughput: %llu read / %llu write bytes/sec\n",
            (unsigned long long)snapshot->lifetime_max_read_bytes_per_sec,
            (unsigned long long)snapshot->lifetime_max_write_bytes_per_sec);
    } else {
        wprintf(L"Lifetime statistics: unavailable\n");
    }
    return TRUE;
}

static BOOL status_command(LPCWSTR mount_point, BOOL json_output)
{
    AIMTK_RAMDISK_TELEMETRY snapshot;
    ULONGLONG now, age_ms;
    DWORD error = ERROR_SUCCESS;
    if (!read_live_telemetry(mount_point, &snapshot, &error)) {
        fwprintf(stderr,
            L"Cannot read telemetry for '%ls' (Windows error %lu). "
            L"Check the mount-point spelling and confirm its RamDyn process is running.\n",
            mount_point ? mount_point : L"(null)", error);
        return FALSE;
    }

    now = GetTickCount64();
    age_ms = now >= snapshot.last_update_tick_ms ? now - snapshot.last_update_tick_ms : 0;
    return json_output ?
        print_live_status_json(mount_point, &snapshot, age_ms, FALSE, 0, NULL, 0) :
        print_live_status_human(mount_point, &snapshot, age_ms);
}

static BOOL print_watch_error_json(LPCWSTR mount_point, DWORD error,
    ULONGLONG observed_at_utc)
{
    WBUF output = {0};
    wbuf_text(&output, L"{\n  \"mountPoint\": ");
    wbuf_json_string(&output, mount_point);
    wbuf_text(&output, L",\n  \"observedAtUtc\": ");
    wbuf_filetime_utc(&output, observed_at_utc);
    wbuf_text(&output, L",\n  \"telemetryAvailable\": false,\n  \"windowsError\": ");
    wbuf_number(&output, error);
    wbuf_text(&output, L"\n}\n");
    wbuf_compact_json(&output);
    wbuf_char(&output, L'\n');
    if (output.failed || !output.data) {
        free(output.data);
        fwprintf(stderr, L"Out of memory while building watch JSON.\n");
        return FALSE;
    }
    if (!write_status_json_stdout(output.data)) {
        fwprintf(stderr, L"Failed writing watch JSON to standard output (Windows error %lu).\n",
            GetLastError());
        free(output.data);
        return FALSE;
    }
    free(output.data);
    return TRUE;
}

static BOOL watch_command(LPCWSTR mount_point, DWORD interval_ms, BOOL json_lines)
{
    BOOL output_ok = TRUE;
    InterlockedExchange(&g_watch_stop_requested, 0);
    if (!SetConsoleCtrlHandler(watch_console_control_handler, TRUE)) {
        fwprintf(stderr, L"Cannot install Ctrl+C handler (Windows error %lu).\n",
            GetLastError());
        return FALSE;
    }

    while (!InterlockedCompareExchange(&g_watch_stop_requested, 0, 0)) {
        AIMTK_RAMDISK_TELEMETRY snapshot;
        DWORD error = ERROR_SUCCESS;
        ULONGLONG observed_at_utc = current_filetime_utc();
        ULONGLONG now, age_ms, deadline = GetTickCount64() + interval_ms;

        if (!read_live_telemetry(mount_point, &snapshot, &error)) {
            if (json_lines) {
                output_ok = print_watch_error_json(mount_point, error, observed_at_utc);
            } else {
                WCHAR timestamp[40];
                if (format_filetime_utc(observed_at_utc, timestamp, _countof(timestamp)))
                    fwprintf(stderr, L"[%ls] telemetry unavailable for '%ls' (Windows error %lu).\n",
                        timestamp, mount_point, error);
                else
                    fwprintf(stderr, L"Telemetry unavailable for '%ls' (Windows error %lu).\n",
                        mount_point, error);
            }
        } else {
            now = GetTickCount64();
            age_ms = now >= snapshot.last_update_tick_ms ?
                now - snapshot.last_update_tick_ms : 0;
            if (json_lines) {
                output_ok = print_live_status_json(mount_point, &snapshot, age_ms,
                    TRUE, 0, NULL, observed_at_utc);
            } else {
                WCHAR timestamp[40];
                if (format_filetime_utc(observed_at_utc, timestamp, _countof(timestamp)))
                    wprintf(L"Sample UTC: %ls\n", timestamp);
                print_live_status_human(mount_point, &snapshot, age_ms);
                wprintf(L"\n");
                fflush(stdout);
            }
        }

        if (!output_ok || InterlockedCompareExchange(&g_watch_stop_requested, 0, 0))
            break;

        while (!InterlockedCompareExchange(&g_watch_stop_requested, 0, 0)) {
            ULONGLONG current = GetTickCount64();
            DWORD remaining;
            if (current >= deadline)
                break;
            remaining = (DWORD)(deadline - current);
            Sleep(remaining > 100 ? 100 : remaining);
        }
    }

    SetConsoleCtrlHandler(watch_console_control_handler, FALSE);
    return output_ok;
}

static BOOL profile_mount_point(const PROFILE *profile,
    LPWSTR mount_point, SIZE_T mount_point_chars)
{
    DWORD i;
    if (!profile || !mount_point || mount_point_chars < 3)
        return FALSE;

    if (profile->slot >= L'A' && profile->slot <= L'Z') {
        mount_point[0] = profile->slot;
        mount_point[1] = L':';
        mount_point[2] = 0;
        return TRUE;
    }

    if (profile->slot >= L'0' && profile->slot <= L'9') {
        for (i = 0; i < profile->count; ++i) {
            const SETTING *setting = &profile->settings[i];
            size_t length;
            if (_wcsicmp(setting->name, L"RDMountPoint"))
                continue;
            length = wcslen(setting->string_value);
            if (!length || length >= mount_point_chars)
                return FALSE;
            CopyMemory(mount_point, setting->string_value,
                (length + 1) * sizeof(WCHAR));
            return TRUE;
        }
    }

    return FALSE;
}

static BOOL print_unavailable_status_json(LPCWSTR mount_point, DWORD error,
    WCHAR profile_slot, const SYNC_STATUS_SNAPSHOT *sync_status)
{
    WBUF output = {0};
    wbuf_text(&output, L"{\n  \"mountPoint\": ");
    wbuf_json_string(&output, mount_point);
    if (profile_slot) {
        WCHAR slot_text[2] = {profile_slot, 0};
        wbuf_text(&output, L",\n  \"profileSlot\": ");
        wbuf_json_string(&output, slot_text);
    }
    wbuf_text(&output, L",\n  \"telemetryAvailable\": false,\n  \"windowsError\": ");
    wbuf_number(&output, error);
    if (sync_status)
        wbuf_sync_status(&output, sync_status);
    wbuf_text(&output, L"\n}\n");
    wbuf_compact_json(&output);
    wbuf_char(&output, L'\n');
    if (output.failed || !output.data) {
        free(output.data);
        fwprintf(stderr, L"Out of memory while building unavailable status JSON.\n");
        return FALSE;
    }
    if (!write_status_json_stdout(output.data)) {
        fwprintf(stderr, L"Failed writing status JSON to standard output (Windows error %lu).\n",
            GetLastError());
        free(output.data);
        return FALSE;
    }
    free(output.data);
    return TRUE;
}

/*
 * Reports every profile stored in the existing configuration registry key.
 * A configured profile is included even when its RamDyn telemetry mapping is
 * absent, so callers can distinguish stopped disks from an empty profile list.
 */
static BOOL status_all_command(BOOL json_lines)
{
    CONFIG *config = (CONFIG*)calloc(1, sizeof(CONFIG));
    HKEY registry_key = NULL;
    DWORD i, configured = 0;
    DWORD wanted_drive;
    LONG registry_error;
    BOOL output_ok = TRUE;

    if (!config) return FALSE;
    if (!load_registry_config(config)) {
        free(config);
        return FALSE;
    }

    wanted_drive = (DWORD)configured_wanted_drive(config);
    registry_error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, AIMTK_REG_PATH, 0,
        KEY_QUERY_VALUE, &registry_key);
    if (registry_error != ERROR_SUCCESS) {
        fwprintf(stderr, L"Cannot read synchronization status from HKLM\\%ls (Windows error %ld).\n",
            AIMTK_REG_PATH, registry_error);
        free(config);
        return FALSE;
    }

    for (i = 0; i < config->profile_count; ++i) {
        const PROFILE *profile = &config->profiles[i];
        WCHAR mount_point[MAX_PATH];
        AIMTK_RAMDISK_TELEMETRY snapshot;
        SYNC_STATUS_SNAPSHOT sync_status;
        DWORD error = ERROR_SUCCESS;
        ULONGLONG now, age_ms;

        ZeroMemory(&sync_status, sizeof(sync_status));
        read_sync_status_snapshot(registry_key, profile->slot,
            (WCHAR)wanted_drive, &sync_status);

        if (!profile_mount_point(profile, mount_point, _countof(mount_point))) {
            if (json_lines) {
                if (!print_unavailable_status_json(L"(invalid configured mount point)",
                        ERROR_INVALID_DATA, profile->slot, &sync_status))
                    output_ok = FALSE;
            } else {
                wprintf(L"Profile [%lc]: invalid or missing mount-point configuration\n",
                    profile->slot);
                print_sync_status_human(&sync_status);
                wprintf(L"\n");
            }
            ++configured;
            if (!output_ok) break;
            continue;
        }

        ++configured;
        if (!read_live_telemetry(mount_point, &snapshot, &error)) {
            if (json_lines) {
                if (!print_unavailable_status_json(mount_point, error,
                        profile->slot, &sync_status))
                    output_ok = FALSE;
            } else {
                wprintf(L"Profile [%lc] — %ls: telemetry unavailable (Windows error %lu)\n",
                    profile->slot, mount_point, error);
                print_sync_status_human(&sync_status);
                wprintf(L"\n");
            }
            if (!output_ok) break;
            continue;
        }

        now = GetTickCount64();
        age_ms = now >= snapshot.last_update_tick_ms ? now - snapshot.last_update_tick_ms : 0;
        if (json_lines) {
            if (!print_live_status_json(mount_point, &snapshot, age_ms,
                    TRUE, profile->slot, &sync_status, 0))
                output_ok = FALSE;
        } else {
            wprintf(L"Profile [%lc]\n", profile->slot);
            if (!print_live_status_human(mount_point, &snapshot, age_ms))
                output_ok = FALSE;
            print_sync_status_human(&sync_status);
            wprintf(L"\n");
        }
        if (!output_ok) break;
    }

    if (!configured) {
        if (json_lines)
            fwprintf(stderr, L"No configured RAM-disk profiles were found.\n");
        else
            wprintf(L"No configured RAM-disk profiles were found.\n");
        output_ok = FALSE;
    }

    if (registry_key)
        RegCloseKey(registry_key);
    free(config);
    return output_ok;
}

static BOOL list_config(void)
{
    CONFIG *config = (CONFIG*)calloc(1, sizeof(CONFIG));
    DWORD i, j;
    if (!config) return FALSE;
    if (!load_registry_config(config)) { free(config); return FALSE; }
    wprintf(L"Defaults: %lu setting(s)\n", config->default_count);
    wprintf(L"Profiles: %lu\n", config->profile_count);
    for (i = 0; i < config->profile_count; ++i) {
        PROFILE *profile = &config->profiles[i];
        const WCHAR *mount = NULL;
        const WCHAR *label = NULL;
        DWORD size = 0, unit = 1;
        for (j = 0; j < profile->count; ++j) {
            SETTING *s = &profile->settings[j];
            if (!_wcsicmp(s->name, L"RDMountPoint")) mount = s->string_value;
            else if (!_wcsicmp(s->name, L"Label")) label = s->string_value;
            else if (!_wcsicmp(s->name, L"DriveSize")) size = s->number;
            else if (!_wcsicmp(s->name, L"Unit")) unit = s->number;
        }
        if (profile->slot >= L'0' && profile->slot <= L'9')
            wprintf(L"  [%lc] folder mount point: %ls%ls%ls (%lu setting(s))\n",
                profile->slot, mount ? mount : L"(missing RDMountPoint)",
                label ? L" — " : L"", label ? label : L"", profile->count);
        else
            wprintf(L"  [%lc] drive-letter profile%ls%ls; configured size %lu %ls (%lu setting(s))\n",
                profile->slot, label ? L" — " : L"", label ? label : L"", size,
                unit == 0 ? L"KB" : unit == 1 ? L"MB" : L"GB", profile->count);
    }
    free(config);
    return TRUE;
}

static void usage(void)
{
    wprintf(L"AIM Toolkit configuration CLI\n\n"
        L"Usage:\n"
        L"  aimtk-cli list\n"
        L"  aimtk-cli status <mount-point> [--json]\n"
        L"  aimtk-cli status --all [--jsonl]\n"
        L"  aimtk-cli watch <mount-point> [--interval-ms 1000] [--jsonl]\n"
        L"  aimtk-cli export <file.json>\n"
        L"  aimtk-cli validate <file.json> [--json]\n"
        L"  aimtk-cli import <file.json>\n\n"
        L"Import merges the supplied defaults/profile values into HKLM\\%ls.\n"
        L"Unspecified settings and profiles are retained. Import requires elevation.\n"
        L"Only recognized AIM configuration fields are read or written; import does not\n"
        L"mount or unmount disks. status is read-only and reports live telemetry.\n"
        L"status --all enumerates configured profiles and includes saved synchronization status;\n"
        L"--jsonl emits one JSON object per line.\n"
        L"watch streams repeated telemetry samples until Ctrl+C; JSONL mode emits one sample per line.\n",
        AIMTK_REG_PATH);
}

int wmain(int argc, WCHAR **argv)
{
    BOOL result = FALSE;
    if (argc < 2 || !wcscmp(argv[1], L"--help") || !wcscmp(argv[1], L"-h")) {
        usage();
        return argc < 2 ? 2 : 0;
    }
    if (!wcscmp(argv[1], L"list")) {
        if (argc != 2) { usage(); return 2; }
        result = list_config();
    } else if (!_wcsicmp(argv[1], L"status")) {
        BOOL json_output = FALSE;
        if (argc < 3) { usage(); return 2; }
        if (!_wcsicmp(argv[2], L"--all")) {
            if (argc == 4 && !_wcsicmp(argv[3], L"--jsonl"))
                json_output = TRUE;
            else if (argc != 3) { usage(); return 2; }
            result = status_all_command(json_output);
        } else {
            if (argc == 4 && !_wcsicmp(argv[3], L"--json"))
                json_output = TRUE;
            else if (argc != 3) { usage(); return 2; }
            result = status_command(argv[2], json_output);
        }
    } else if (!_wcsicmp(argv[1], L"watch")) {
        DWORD interval_ms = WATCH_DEFAULT_INTERVAL_MS;
        BOOL json_lines = FALSE;
        BOOL interval_seen = FALSE;
        int i;
        if (argc < 3) { usage(); return 2; }
        for (i = 3; i < argc; ++i) {
            if (!_wcsicmp(argv[i], L"--jsonl") && !json_lines) {
                json_lines = TRUE;
            } else if (!_wcsicmp(argv[i], L"--interval-ms") &&
                !interval_seen && i + 1 < argc) {
                if (!parse_watch_interval(argv[++i], &interval_ms)) {
                    fwprintf(stderr, L"Watch interval must be an integer from %lu to %lu milliseconds.\n",
                        WATCH_MIN_INTERVAL_MS, WATCH_MAX_INTERVAL_MS);
                    return 2;
                }
                interval_seen = TRUE;
            } else {
                usage();
                return 2;
            }
        }
        result = watch_command(argv[2], interval_ms, json_lines);
    } else if (!wcscmp(argv[1], L"export")) {
        if (argc != 3) { usage(); return 2; }
        result = export_config(argv[2]);
    } else if (!wcscmp(argv[1], L"validate")) {
        BOOL json_output = FALSE;
        if (argc == 4 && !_wcsicmp(argv[3], L"--json"))
            json_output = TRUE;
        else if (argc != 3) { usage(); return 2; }
        result = validate_config_file(argv[2], json_output);
    } else if (!wcscmp(argv[1], L"import")) {
        if (argc != 3) { usage(); return 2; }
        result = import_config(argv[2]);
    } else {
        usage();
        return 2;
    }
    return result ? 0 : 1;
}
