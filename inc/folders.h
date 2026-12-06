#ifndef AIMTK_FOLDERS_H
#define AIMTK_FOLDERS_H

#include <wchar.h>

#define AIMTK_AUTO_FOLDER_LIST_MAX_CHARS 8192
#define AIMTK_DEFAULT_AUTO_FOLDER_LIST \
    L"Temp\\User\r\n" \
    L"Temp\\System\r\n" \
    L"AppDataLocal_Redirects\\Microsoft\\EdgeCache\r\n" \
    L"AppDataLocal_Redirects\\Thinstall\r\n" \
    L"AppDataLocal_Redirects\\CrashDumps\r\n" \
    L"AppDataLocal_Redirects\\DjVuImager\r\n" \
    L"AppDataLocal_Redirects\\Lege\\djvu_temp\r\n" \
    L"AppDataLocal_Redirects\\EBWebView\\Crashpad\r\n" \
    L"GBE\\backup\r\n" \
    L"GBE\\output\r\n" \
    L"AppDataLocal_Redirects\\.Icecream Ebook Reader\\Bookshelf\r\n" \
    L"AppDataLocal_Redirects\\.Icecream Ebook Reader\\Import"

static BOOL AIMTKFolderComponentIsReserved(LPCWSTR component, SIZE_T length)
{
    SIZE_T stem = 0;

    while (stem < length && component[stem] != L'.')
        ++stem;

    if ((stem == 3 &&
            (!_wcsnicmp(component, L"CON", 3) ||
             !_wcsnicmp(component, L"PRN", 3) ||
             !_wcsnicmp(component, L"AUX", 3) ||
             !_wcsnicmp(component, L"NUL", 3))) ||
        (stem == 6 && !_wcsnicmp(component, L"CLOCK$", 6)) ||
        (stem == 6 && (!_wcsnicmp(component, L"CONIN$", 6) ||
                       !_wcsnicmp(component, L"CONOUT$", 6))) ||
        (stem == 4 &&
            ((!_wcsnicmp(component, L"COM", 3) ||
              !_wcsnicmp(component, L"LPT", 3)) &&
             component[3] >= L'1' && component[3] <= L'9')))
        return TRUE;

    return FALSE;
}

/* Accept only non-rooted paths whose components cannot escape the RAM disk. */
static BOOL AIMTKValidateRelativeFolderPath(LPCWSTR path)
{
    SIZE_T length, component_start = 0, i;

    if (!path || !*path || path[0] == L'\\' || path[0] == L'/')
        return FALSE;

    length = wcslen(path);
    if (!length || length >= MAX_PATH)
        return FALSE;

    for (i = 0; i <= length; ++i) {
        WCHAR ch = path[i];

        if (ch == 0 || ch == L'\\' || ch == L'/') {
            SIZE_T component_length = i - component_start;

            if (!component_length ||
                (component_length == 1 && path[component_start] == L'.') ||
                (component_length == 2 && path[component_start] == L'.' &&
                    path[component_start + 1] == L'.') ||
                path[i - 1] == L'.' || path[i - 1] == L' ' ||
                AIMTKFolderComponentIsReserved(path + component_start, component_length))
                return FALSE;

            component_start = i + 1;
            continue;
        }

        if (ch < 32 || ch == L':' || ch == L'<' || ch == L'>' ||
            ch == L'"' || ch == L'|' || ch == L'?' || ch == L'*')
            return FALSE;
    }

    return TRUE;
}

/* Folder lists are REG_SZ values with one relative path per line. Blank lines
   are ignored; the character limit bounds registry and UI memory use without
   imposing a fixed number of folders. */
static BOOL AIMTKValidateAutoFolderList(LPCWSTR folder_list, DWORD max_chars,
    DWORD *bad_line)
{
    const WCHAR *cursor;
    SIZE_T length;
    DWORD line_number = 1;

    if (bad_line) *bad_line = 0;
    if (!folder_list || !max_chars)
        return FALSE;

    length = wcslen(folder_list);
    if (length >= max_chars)
        return FALSE;

    cursor = folder_list;
    while (*cursor) {
        const WCHAR *line_start = cursor;
        SIZE_T line_length;
        WCHAR path[MAX_PATH];

        while (*cursor && *cursor != L'\r' && *cursor != L'\n')
            ++cursor;

        line_length = (SIZE_T)(cursor - line_start);
        while (line_length && (*line_start == L' ' || *line_start == L'\\t')) {
            ++line_start;
            --line_length;
        }
        while (line_length &&
            (line_start[line_length - 1] == L' ' || line_start[line_length - 1] == L'\\t'))
            --line_length;

        if (line_length) {
            if (line_length >= _countof(path)) {
                if (bad_line) *bad_line = line_number;
                return FALSE;
            }
            CopyMemory(path, line_start, line_length * sizeof(WCHAR));
            path[line_length] = 0;
            if (!AIMTKValidateRelativeFolderPath(path)) {
                if (bad_line) *bad_line = line_number;
                return FALSE;
            }
        }

        if (*cursor == L'\r') {
            ++cursor;
            if (*cursor == L'\n') ++cursor;
            ++line_number;
        } else if (*cursor == L'\n') {
            ++cursor;
            ++line_number;
        }
    }

    return TRUE;
}

#endif
