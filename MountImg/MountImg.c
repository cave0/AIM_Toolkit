#define OEMRESOURCE
#include <windows.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wtsapi32.h>
#include <stdio.h>
#include <locale.h>
#include <winternl.h>
#include <intrin.h>
#include "resource.h"
#pragma GCC diagnostic ignored "-Wunknown-pragmas"
#include "..\inc\common.h"
#include "..\inc\aimtk.h"

static HANDLE (WINAPI *ImScsiOpenDeviceByMountPoint)(LPCWSTR, DWORD);
static BOOL (WINAPI *ImScsiGetDeviceNumbersForVolumeEx)(HANDLE, PDEVICE_NUMBER, LPBYTE, DWORD, LPDWORD);

#define WM_COPYGLOBALDATA 0x0049

static SERVICE_STATUS_HANDLE SvcStatusHandle;
static SERVICE_STATUS SvcStatus = {SERVICE_WIN32_OWN_PROCESS, SERVICE_RUNNING, SERVICE_ACCEPT_STOP, NO_ERROR, 0, 0, 600000};
static SC_HANDLE h_svc;

static HINSTANCE hinst;
static HICON hIcon;
static RECT icon_coord;
static HWND hDialog;
static DWORD mask0 = 0, show_explorer = 1;
static HKEY registry_key;

static char dev_list[] = {'h', 'c'};
static char ro_list[] = {'w', 'o'};
static char *ro_discutils_list[] = {"writable", "readonly"};
static char *rm_list[] = {"fix", "rem"};
static char *init_list[] = {"", " -p \"\""};

static WCHAR filename[MAX_PATH] = {}, mountdir[MAX_PATH] = {};
static WCHAR drive_list[28][4] = {}, drive[MAX_PATH + 2] = {};
static WCHAR module_name[MAX_PATH + 16], txt[1024] = {};

static BYTE init_ok = FALSE;
static UINT cmdline_dev_type = 0, dev_type;
static _Bool cmdline_mount = FALSE;
static BOOL mount_point = FALSE, readonly = FALSE, removable = FALSE, new_file, win_boot;
static WCHAR cmdline_drive_letter = 0;

static TOOLINFO ti;
static HWND hTTip;
static HWND hwnd_edit1, hwnd_combo2, hwnd_pbutton2, hwnd_pbutton3, hwnd_check1, hwnd_check2, hwnd_check3, hwnd_rb3, hwnd_rb4, hwnd_ok;
static COMBOBOXINFO combo1;


enum {
	TITLE,
	CTRL_1, CTRL_2, CTRL_3, CTRL_4, CTRL_5, CTRL_6, CTRL_7, CTRL_8, CTRL_9, CTRL_10, CTRL_11, CTRL_12, CTRL_13, CTRL_14,
	TTIP_1, TTIP_2, TTIP_3, TTIP_4, TTIP_5, TTIP_6, TTIP_7,
	ERR_1, ERR_2, ERR_3, ERR_4, ERR_5, ERR_6,
	CREA_0, CREA_1, CREA_2, CREA_3, CREA_4, CREA_5, CREA_6, CREA_7,
	UNIT_1, UNIT_2, UNIT_3, UNIT_4, UNIT_5, UNIT_6,
	NB_TXT
};
static WCHAR *t[NB_TXT] = {};

static void load_lang()
{
	HANDLE h;
	LARGE_INTEGER size;
	WCHAR *buf, *current_str, *context;
	DWORD dw;
	int i;

	if ((h = CreateFile(L"lang.txt", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL)) == INVALID_HANDLE_VALUE) {
		MessageBoxA(NULL, "Warning: cannot find lang.txt.", "AIM Toolkit", MB_ICONERROR);
		return;
	}
	GetFileSizeEx(h, &size);
	if (size.QuadPart > 1 << 17) {
		CloseHandle(h);
		return;
	}
	buf = VirtualAlloc(NULL, size.QuadPart + sizeof(WCHAR), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
	ReadFile(h, buf, size.LowPart, &dw, NULL);
	CloseHandle(h);
	if (!(current_str = wcsstr(buf, L"[MountImg]"))) return;
	wcstok(current_str, L"\r\n", &context);
	for (i = 0; i < NB_TXT; i++)
		t[i] = wcstok(NULL, L"\r\n", &context);
	size.LowPart /= sizeof(WCHAR);
	for (i = 0; i < size.LowPart; i++)
		if (buf[i] == '#') buf[i] = '\n';
	setlocale(LC_ALL, "");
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
	return (dw != 0);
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

static void file_check()
{
	WCHAR *ext;

	ext = PathFindExtension(filename);
	dev_type = !_wcsicmp(ext, L".iso") || !_wcsicmp(ext, L".nrg") || !_wcsicmp(ext, L".bin");
	CheckRadioButton(hDialog, ID_RB3, ID_RB4, ID_RB3 + dev_type);
}

static int get_reg_max()
{
	int max = -1;
	DWORD data_size = sizeof max;

	RegQueryValueEx(registry_key, L"ImMaxReg", NULL, NULL, (void*)&max, &data_size);
	return max;
}

static int reg_remove()
{
	WCHAR param_name[16], *param_name_ptr, reg_filename[MAX_PATH];
	DWORD data_size;
	int i, first_free, last_valid, max;

	first_free = last_valid = -1;
	max = get_reg_max();
	for (i = 0;; i++) {
		param_name_ptr = param_name + _snwprintf(param_name, _countof(param_name), L"Im%d", i);
		wcscpy(param_name_ptr, L"FileName");
		data_size = sizeof reg_filename;
		if (RegQueryValueEx(registry_key, param_name, NULL, NULL, (void*)reg_filename, &data_size) == ERROR_SUCCESS) {
			if (wcscmp(reg_filename, filename))
				last_valid = i;
			else {
				RegDeleteValue(registry_key, param_name);
				wcscpy(param_name_ptr, L"MountPoint");
				RegDeleteValue(registry_key, param_name);
				wcscpy(param_name_ptr, L"Param");
				RegDeleteValue(registry_key, param_name);
				if (first_free == -1) first_free = i;
			}
		} else {
			if (first_free == -1) first_free = i;
			if (i > max) break;
		}
	}
	RegSetValueEx(registry_key, L"ImMaxReg", 0, REG_DWORD, (void*)&last_valid, sizeof last_valid);

	return first_free;
}

static void reg_save()
{
	WCHAR param_name[16], *param_name_ptr;
	DWORD param;
	int i, max;

	i = reg_remove();
	max = get_reg_max();
	if (i > max) RegSetValueEx(registry_key, L"ImMaxReg", 0, REG_DWORD, (void*)&i, sizeof i);
	param_name_ptr = param_name + _snwprintf(param_name, _countof(param_name), L"Im%d", i);
	wcscpy(param_name_ptr, L"FileName");
	RegSetValueEx(registry_key, param_name, 0, REG_SZ, (void*)filename, (wcslen(filename) + 1) * sizeof(WCHAR));
	wcscpy(param_name_ptr, L"MountPoint");
	RegSetValueEx(registry_key, param_name, 0, REG_SZ, (void*)drive, (wcslen(drive) + 1) * sizeof(WCHAR));
	param = (dev_type << 16) + (removable << 1) + readonly;
	wcscpy(param_name_ptr, L"Param");
	RegSetValueEx(registry_key, param_name, 0, REG_QWORD, (void*)&param, sizeof param);
}

static void disp_controls()
{
	ShowWindow(hwnd_combo2, !mount_point);
	ShowWindow(hwnd_edit1, mount_point);
	ShowWindow(hwnd_pbutton2, mount_point);
	EnableWindow(hwnd_ok, filename[0] && (!mount_point || mountdir[0]));
}

static DWORD __stdcall UnmountDrive(LPVOID lpParam)
{
	WCHAR cmd_line[MAX_PATH + 20];

	_snwprintf(cmd_line, _countof(cmd_line), L"AIMtk-Dlg RM \"%s\"", lpParam);
	start_process(cmd_line, TRUE);
	init_ok = TRUE;
	mount_point = IsDlgButtonChecked(hDialog, ID_RB2);
	disp_controls();
	EnableWindow(hwnd_pbutton3, TRUE);
	return 0;
}

static INT_PTR __stdcall CreateFile_Proc(HWND hDlg, UINT Msg, WPARAM wParam, LPARAM lParam)
{
	HANDLE h;
	PAINTSTRUCT paint;
	WCHAR txt_size[18];
	__int64 size;
	int i, unit;

	switch (Msg)
	{
		case WM_INITDIALOG:
			if (t[0]) {
				SetWindowText(hDlg, t[CREA_0]);
				SetDlgItemText(hDlg, ID_TEXT1, t[CREA_1]);
				SetDlgItemText(hDlg, ID_TEXT2, t[CREA_2]);
				SetDlgItemText(hDlg, ID_CHECK21, t[CREA_3]);
				SetDlgItemText(hDlg, IDOK, t[CREA_4]);
				SetDlgItemText(hDlg, IDCANCEL, t[CREA_5]);
				SetDlgItemText(hDlg, ID_RB21, t[UNIT_1]);
				SetDlgItemText(hDlg, ID_RB22, t[UNIT_2]);
				SetDlgItemText(hDlg, ID_RB23, t[UNIT_3]);
				SetDlgItemText(hDlg, ID_RB24, t[UNIT_4]);
			}
			hIcon = LoadImage(NULL, MAKEINTRESOURCE(OIC_QUES), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE | LR_SHARED);
			icon_coord.left = 13;
			icon_coord.top = 11;
			icon_coord.right = 0;
			icon_coord.bottom = 0;
			MapDialogRect(hDlg, &icon_coord);

			CheckRadioButton(hDlg, ID_RB21, ID_RB24, ID_RB21);
			CheckDlgButton(hDlg, ID_CHECK21, !mount_point);

			return TRUE;

		case WM_PAINT:
			DrawIcon(BeginPaint(hDlg, &paint), icon_coord.left, icon_coord.top, hIcon);
			EndPaint(hDlg, &paint);
			return TRUE;

		case WM_COMMAND:
			unit = 0;
			for (i = 0; i < 4; i++)
				if (IsDlgButtonChecked(hDlg, ID_RB21 + i)) unit = 10 * i;

			GetDlgItemText(hDlg, ID_EDIT21, txt_size, _countof(txt_size));
			size = min(_wtoi64(txt_size), _I64_MAX >> unit) << unit;
			EnableWindow(GetDlgItem(hDlg, IDOK), size > 0);

			if (LOWORD(wParam) == IDOK) {
				if ((h = CreateFile(filename, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL)) == INVALID_HANDLE_VALUE) {
					MessageBox(hDlg, t[CREA_6], L"AIM Toolkit", MB_ICONERROR);
					return TRUE;
				}
				SetFilePointerEx(h, (LARGE_INTEGER)size, NULL, FILE_BEGIN);
				if (!SetEndOfFile(h)) {
					CloseHandle(h);
					DeleteFile(filename);
					MessageBox(hDlg, t[CREA_7], L"AIM Toolkit", MB_ICONERROR);
					return TRUE;
				}
				CloseHandle(h);
				new_file = TRUE;
				if (!(i = IsDlgButtonChecked(hDlg, ID_CHECK21))) file_check();
				EndDialog(hDlg, i);
			}

			if (LOWORD(wParam) == IDCANCEL)
				EndDialog(hDlg, FALSE);

			return TRUE;

		default:
			return FALSE;
	}
}

static DWORD __stdcall Mount(LPVOID lpParam)
{
	WCHAR cmdline1[MAX_PATH + 70], cmdline2[MAX_PATH + 70];
	WCHAR *cmdline_ptr[3] = {cmdline1, cmdline2, drive};
	REPARSE_GUID_DATA_BUFFER reparse_data = {IO_REPARSE_TAG_MOUNT_POINT};
	HANDLE h;
	__int64 pipe;
	DWORD dw;
	int i, error = 0;

	if (mount_point) {
		wcscpy(drive, mountdir);
		h = CreateFile(drive, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
		DeviceIoControl(h, FSCTL_DELETE_REPARSE_POINT, &reparse_data, REPARSE_GUID_DATA_BUFFER_HEADER_SIZE, NULL, 0, &dw, NULL);
		CloseHandle(h);
	}

	pipe = _rdtsc();
	_snwprintf(cmdline1, _countof(cmdline1) - 1, L"--name=AIM%llx --io=shm --filename=\"%s\" --%S", pipe, filename, ro_discutils_list[readonly]);
	cmdline1[_countof(cmdline1) - 1] = 0;
	_snwprintf(cmdline2, _countof(cmdline2) - 1, L"-o shm,%Cd,r%C,%S -f AIM%llx%S", dev_list[dev_type], ro_list[readonly], rm_list[removable], pipe, init_list[new_file]);
	cmdline2[_countof(cmdline2) - 1] = 0;
	h = CreateSemaphoreA(NULL, 0, 2, "Global\\MountImgSvcSema");
	StartService(h_svc, 3, (void*)cmdline_ptr);
	error = WaitForSingleObject(h, 15000) != WAIT_OBJECT_0 || WaitForSingleObject(h, 0) == WAIT_OBJECT_0;
	CloseHandle(h);

	if (error) {
		MessageBox(hDialog, t[ERR_1], L"AIM Toolkit", MB_ICONERROR);
		EnableWindow(hwnd_pbutton3, TRUE);
		EnableWindow(hwnd_ok, TRUE);
		SetDlgItemText(hDialog, IDOK, L"OK");
		init_ok = TRUE;
		if (cmdline_mount) {
			cmdline_mount = FALSE;
			EnableWindow(hDialog, TRUE);
			SendMessage(hDialog, WM_NEXTDLGCTL, (WPARAM)combo1.hwndItem, TRUE);
			file_check();
		}
		return 0;
	}

	if (win_boot) reg_save();

	if (drive[0] && !cmdline_mount && show_explorer) {
		i = 0;
		if (mount_point) PathAddBackslash(drive);
		do {
			if (GetVolumeInformation(drive, NULL, 0, NULL, NULL, NULL, NULL, 0)) {
				ShellExecute(NULL, NULL, drive, NULL, NULL, SW_SHOWNORMAL);
				break;
			}
			Sleep(100);
		} while (++i < 100);
	}

	EndDialog(hDialog, 0);

	return 0;
}

static INT_PTR __stdcall DlgProc(HWND hDlg, UINT Msg, WPARAM wParam, LPARAM lParam)
{
	OPENFILENAME ofn = {sizeof ofn};
	BROWSEINFO bi = {};
	LPITEMIDLIST pid_folder; // PIDLIST_ABSOLUTE on MSDN
	WIN32_FIND_DATA FindFileData;
	HANDLE h;
	DWORD param, flags, mask, data_size;
	WCHAR c, param_name[24], *param_name_ptr;
	BOOL is_AIM;
	int i, n_drive, select, max;

	switch (Msg)
	{
		case WM_INITDIALOG:
			hDialog = hDlg;
			SendMessage(hDlg, WM_SETICON, ICON_SMALL, (LPARAM)LoadImage(hinst, MAKEINTRESOURCE(1), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE));

			// set localized strings
			if (t[0]) {
				SetDlgItemText(hDlg, ID_TITLE, t[TITLE]);
				SetDlgItemText(hDlg, ID_TEXT1, t[CTRL_1]);
				SetDlgItemText(hDlg, ID_RB1, t[CTRL_2]);
				SetDlgItemText(hDlg, ID_RB2, t[CTRL_3]);
				SetDlgItemText(hDlg, ID_PBUTTON3, t[CTRL_4]);
				SetDlgItemText(hDlg, ID_TEXT2, t[CTRL_5]);
				SetDlgItemText(hDlg, ID_RB3, t[CTRL_6]);
				SetDlgItemText(hDlg, ID_RB4, t[CTRL_7]);
				SetDlgItemText(hDlg, ID_CHECK1, t[CTRL_8]);
				SetDlgItemText(hDlg, ID_CHECK2, t[CTRL_9]);
				SetDlgItemText(hDlg, ID_CHECK3, t[CTRL_10]);
				SetDlgItemText(hDlg, IDOK, t[CTRL_11]);
				SetDlgItemText(hDlg, IDCANCEL, t[CTRL_12]);
			}

			// initialize tooltips
			hTTip = CreateWindow(TOOLTIPS_CLASS, NULL, TTS_ALWAYSTIP | TTS_NOPREFIX, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, NULL, NULL, hinst, NULL); 
			ti.cbSize = sizeof(TOOLINFO);
			ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
			ti.hwnd = hDlg;
			ti.lpszText = LPSTR_TEXTCALLBACK;
			combo1.cbSize = sizeof(COMBOBOXINFO);
			ti.uId = (UINT_PTR)(hwnd_pbutton3 = GetDlgItem(hDlg, ID_PBUTTON3));
			SendMessage(hTTip, TTM_ADDTOOL, 0, (LPARAM)&ti);
			GetComboBoxInfo(GetDlgItem(hDlg, ID_COMBO1), &combo1);
			ti.uId = (UINT_PTR)(combo1.hwndItem);
			SendMessage(hTTip, TTM_ADDTOOL, 0, (LPARAM)&ti);
			ti.uId = (UINT_PTR)(hwnd_edit1 = GetDlgItem(hDlg, ID_EDIT1));
			SendMessage(hTTip, TTM_ADDTOOL, 0, (LPARAM)&ti);
			ti.uId = (UINT_PTR)(hwnd_check1 = GetDlgItem(hDlg, ID_CHECK1));
			SendMessage(hTTip, TTM_ADDTOOL, 0, (LPARAM)&ti);
			ti.uId = (UINT_PTR)(hwnd_check2 = GetDlgItem(hDlg, ID_CHECK2));
			SendMessage(hTTip, TTM_ADDTOOL, 0, (LPARAM)&ti);
			ti.uId = (UINT_PTR)(hwnd_rb3 = GetDlgItem(hDlg, ID_RB3));
			SendMessage(hTTip, TTM_ADDTOOL, 0, (LPARAM)&ti);
			ti.uId = (UINT_PTR)(hwnd_rb4 = GetDlgItem(hDlg, ID_RB4));
			SendMessage(hTTip, TTM_ADDTOOL, 0, (LPARAM)&ti);
			ti.uId = (UINT_PTR)(hwnd_check3 = GetDlgItem(hDlg, ID_CHECK3));
			SendMessage(hTTip, TTM_ADDTOOL, 0, (LPARAM)&ti);
			SendMessage(hTTip, TTM_SETMAXTIPWIDTH, 0, 1000);

			hwnd_combo2 = GetDlgItem(hDlg, ID_COMBO2);
			hwnd_pbutton2 = GetDlgItem(hDlg, ID_PBUTTON2);

			SendMessage(combo1.hwndCombo, CB_LIMITTEXT, _countof(filename) - 1, 0);
			// load file list
			max = get_reg_max();
			for (i = 0; i <= max; i++) {
				_snwprintf(param_name, _countof(param_name), L"Im%dFileName", i);
				data_size = MAX_PATH;
				if (RegQueryValueEx(registry_key, param_name, NULL, NULL, (void*)txt, &data_size) == ERROR_SUCCESS)
					SendMessage(combo1.hwndCombo, CB_ADDSTRING, 0, (LPARAM)txt);
			}
			SetDlgItemText(hDlg, ID_COMBO1, filename);

			CheckRadioButton(hDlg, ID_RB1, ID_RB2, ID_RB1 + mount_point);

			// set list of available drives
			SendMessage(hwnd_combo2, CB_ADDSTRING, 0, (LPARAM)L"Auto");
			n_drive = 1;
			select = 0;
			mask = mask0 | GetLogicalDrives();
			wcscpy(txt, L"A:");
			for (c = 'A'; c <= 'Z'; c++) {
				txt[0] = c;
				is_AIM = FALSE;
				if (!(mask & 1) || (is_AIM = is_AIM_device(txt))) {
					if (c == cmdline_drive_letter) select = n_drive;
					drive_list[n_drive][0] = c;
					drive_list[n_drive][1] = ':';
					SendMessage(hwnd_combo2, CB_ADDSTRING, 0, (LPARAM)drive_list[n_drive++]);
				}
				mask >>= 1;
			}
			SendMessage(hwnd_combo2, CB_SETCURSEL, select, 0);
			if (select) wcscpy(drive, drive_list[select]);

			SendMessage(hwnd_edit1, EM_SETLIMITTEXT, _countof(mountdir) - 1, 0);
			SetDlgItemText(hDlg, ID_EDIT1, mountdir);

			CheckDlgButton(hDlg, ID_CHECK1, readonly);
			CheckDlgButton(hDlg, ID_CHECK2, removable);

			ChangeWindowMessageFilterEx(hDlg, WM_DROPFILES, MSGFLT_ALLOW, NULL);
			ChangeWindowMessageFilterEx(hDlg, WM_COPYGLOBALDATA, MSGFLT_ALLOW, NULL);

			file_check();
			if (cmdline_dev_type) {
				dev_type = cmdline_dev_type - 1;
				CheckRadioButton(hDlg, ID_RB3, ID_RB4, ID_RB3 + dev_type);
			}
			hwnd_ok = GetDlgItem(hDlg, IDOK);
			disp_controls();

			init_ok = TRUE;
			if (cmdline_mount)
				goto mount;
			else {
				EnableWindow(hDlg, TRUE);
				SetFocus(combo1.hwndItem);
			}
			return FALSE;

		case WM_NOTIFY:
			if (((NMHDR*)lParam)->code == TTN_GETDISPINFO) {
				SendMessage(hTTip, TTM_SETDELAYTIME, TTDT_AUTOPOP, ((NMHDR*)lParam)->idFrom == (UINT_PTR)combo1.hwndItem ? 25000 : 15000);
				if (((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_pbutton3)
					((NMTTDISPINFO*)lParam)->lpszText = t[TTIP_1];
				if (((NMHDR*)lParam)->idFrom == (UINT_PTR)combo1.hwndItem)
					((NMTTDISPINFO*)lParam)->lpszText = t[TTIP_2];
				if (((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_edit1)
					((NMTTDISPINFO*)lParam)->lpszText = t[TTIP_3];
				if (((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_rb3 || ((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_rb4)
					((NMTTDISPINFO*)lParam)->lpszText = t[TTIP_4];
				if (((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_check1)
					((NMTTDISPINFO*)lParam)->lpszText = t[TTIP_5];
				if (((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_check2)
					((NMTTDISPINFO*)lParam)->lpszText = t[TTIP_6];
				if (((NMHDR*)lParam)->idFrom == (UINT_PTR)hwnd_check3)
					((NMTTDISPINFO*)lParam)->lpszText = t[TTIP_7];
			}
			return TRUE;

		case WM_DROPFILES:
			if (!DragQueryFile((HDROP)wParam, 0, txt, _countof(filename))) {
				// dragging from a 32-bit process gives invalid high order DWORD in wParam
				ULARGE_INTEGER ptr;
				ptr.QuadPart = (ULONGLONG)GlobalAlloc(GMEM_MOVEABLE, 0);
				GlobalFree((HGLOBAL)ptr.QuadPart);
				ptr.QuadPart -= 16;
				ptr.LowPart = (DWORD)wParam;
				wParam = (WPARAM)ptr.QuadPart;
				DragQueryFile((HDROP)wParam, 0, txt, _countof(filename));
			}
			DragFinish((HDROP)wParam);
			if (PathIsDirectory(txt)) {
				SetDlgItemText(hDlg, ID_EDIT1, txt);
				CheckRadioButton(hDlg, ID_RB1, ID_RB2, ID_RB2);
				mount_point = TRUE;
			} else {
				SetDlgItemText(hDlg, ID_COMBO1, txt);
				wcscpy(filename, txt);
				file_check();
			}
			disp_controls();
			return TRUE;

		case WM_COMMAND:
			if (!init_ok) return FALSE;

			for (i = 0; i < 2; i++)
				if (IsDlgButtonChecked(hDlg, ID_RB3 + i)) dev_type = i;
			readonly = IsDlgButtonChecked(hDlg, ID_CHECK1);
			removable = IsDlgButtonChecked(hDlg, ID_CHECK2);

			if (LOWORD(wParam) == ID_COMBO1) {
				if (HIWORD(wParam) == CBN_EDITCHANGE) {
					GetDlgItemText(hDlg, ID_COMBO1, filename, _countof(filename));
					file_check();
				}
				if (HIWORD(wParam) == CBN_SELCHANGE) {
					SendMessage(combo1.hwndCombo, CB_GETLBTEXT, SendMessage(combo1.hwndCombo, CB_GETCURSEL, 0, 0), (LPARAM)filename);
					txt[0] = 0;
					max = get_reg_max();
					for (i = 0; i <= max; i++) {
						param_name_ptr = param_name + _snwprintf(param_name, _countof(param_name), L"Im%d", i);
						wcscpy(param_name_ptr, L"FileName");
						data_size = sizeof(txt) - sizeof(WCHAR);
						if (RegQueryValueEx(registry_key, param_name, NULL, NULL, (void*)txt, &data_size) == ERROR_SUCCESS && !wcscmp(txt, filename)) {
							wcscpy(param_name_ptr, L"MountPoint");
							data_size = sizeof txt;
							if (RegQueryValueEx(registry_key, param_name, NULL, NULL, (void*)txt, &data_size) == ERROR_SUCCESS) {
								if (txt[0] && txt[1] == ':' && !txt[2]) {
									mount_point = FALSE;
									SendMessage(hwnd_combo2, CB_SELECTSTRING, -1, (LPARAM)txt);
								} else {
									mount_point = TRUE;
									SetDlgItemText(hDlg, ID_EDIT1, txt);
								}
								CheckRadioButton(hDlg, ID_RB1, ID_RB2, ID_RB1 + mount_point);
							}
							wcscpy(param_name_ptr, L"Param");
							data_size = sizeof param;
							if (RegQueryValueEx(registry_key, param_name, NULL, NULL, (void*)&param, &data_size) == ERROR_SUCCESS) {
								CheckDlgButton(hDlg, ID_CHECK1, readonly = param & 1);
								CheckDlgButton(hDlg, ID_CHECK2, removable = (param >> 1) & 1);
								CheckRadioButton(hDlg, ID_RB3, ID_RB4, ID_RB3 + (dev_type = param >> 16));
							}
							break;
						}
					}
				}
			}

			wcscpy(drive, drive_list[SendMessage(hwnd_combo2, CB_GETCURSEL, 0, 0)]);
			GetDlgItemText(hDlg, ID_EDIT1, mountdir, _countof(mountdir));
			mount_point = IsDlgButtonChecked(hDlg, ID_RB2);

			if (LOWORD(wParam) == ID_PBUTTON1) {
				ofn.hwndOwner = hDlg;
				ofn.lpstrFile = filename;
				ofn.nMaxFile = _countof(filename);
				ofn.Flags = OFN_PATHMUSTEXIST | OFN_HIDEREADONLY;
				GetOpenFileName(&ofn);
				if (filename[0]) {
					SetDlgItemText(hDlg, ID_COMBO1, filename);
					file_check();
				}
			}

			disp_controls();

			if (LOWORD(wParam) == ID_PBUTTON2) {
				bi.hwndOwner = hDlg;
				bi.pszDisplayName = mountdir;
				bi.lpszTitle = t[CTRL_14];
				bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
				pid_folder = SHBrowseForFolder(&bi);
				if (pid_folder) {
					SHGetPathFromIDList(pid_folder, mountdir);
					SetDlgItemText(hDlg, ID_EDIT1, mountdir);
				}
			}

			if (LOWORD(wParam) == ID_PBUTTON3) {
				reg_remove();
				SendMessage(combo1.hwndCombo, CB_DELETESTRING, SendMessage(combo1.hwndCombo, CB_FINDSTRINGEXACT, -1, (LPARAM)filename), 0);
				SetDlgItemText(hDlg, ID_COMBO1, filename);
				if (!mount_point && !drive[0]) return TRUE;
				init_ok = FALSE;
				EnableWindow(hwnd_pbutton3, FALSE);
				EnableWindow(hwnd_ok, FALSE);
				CreateThread(NULL, 0, UnmountDrive, mount_point ? mountdir : drive, 0, NULL);
			}

			if (LOWORD(wParam) == IDCANCEL)
				EndDialog(hDlg, 0);

			if (LOWORD(wParam) == IDOK) {
mount:
				win_boot = IsDlgButtonChecked(hDlg, ID_CHECK3);

				// save parameters
				RegSetValueEx(registry_key, L"MountPoint", 0, REG_DWORD, (void*)&mount_point, sizeof mount_point);
				RegSetValueEx(registry_key, L"MountDir", 0, REG_SZ, (void*)mountdir, (wcslen(mountdir) + 1) * sizeof(WCHAR));

				new_file = FALSE;
				if (!PathFileExists(filename) && !DialogBox(hinst, L"CREATE_FILE", hDlg, CreateFile_Proc))
					return TRUE;

				// check mount point
				if (mount_point) {
					GetFullPathName(mountdir, _countof(txt), txt, NULL);
					txt[3] = 0;
					if (!GetVolumeInformation(txt, NULL, 0, NULL, NULL, &flags, NULL, 0) || !(flags & FILE_SUPPORTS_REPARSE_POINTS)) {
						MessageBox(hDlg, t[ERR_2], L"AIM Toolkit", MB_ICONERROR);
						return TRUE;
					}
					FindClose(h = FindFirstFile(mountdir, &FindFileData));
					if (h != INVALID_HANDLE_VALUE && FindFileData.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT && FindFileData.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT) {
						if (MessageBox(hDlg, t[ERR_3], L"AIM Toolkit", MB_YESNO | MB_DEFBUTTON2 | MB_ICONWARNING) == IDNO)
							return TRUE;
					} else if (!PathIsDirectoryEmpty(mountdir)) {
						MessageBox(hDlg, t[ERR_4], L"AIM Toolkit", MB_ICONERROR);
						return TRUE;
					}
				} else
					if (drive[0] && GetLogicalDrives() & 1 << (drive[0] - 'A')) {
						MessageBox(hDlg, t[ERR_5], L"AIM Toolkit", MB_ICONERROR);
						return TRUE;
					}

				init_ok = FALSE;
				EnableWindow(hwnd_pbutton3, FALSE);
				EnableWindow(hwnd_ok, FALSE);
				SetDlgItemText(hDlg, IDOK, t[CTRL_13]);
				if (cmdline_mount) {
					Mount(NULL);
					return FALSE;
				}
				else
					CreateThread(NULL, 0, Mount, NULL, 0, NULL);
			}

			return TRUE;

		default:
			return FALSE;
	}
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
	WCHAR cmd_line[MAX_PATH + 100] = {}, mount_point_txt[MAX_PATH + 10] = {};
	STARTUPINFO si = {sizeof si};
	PROCESS_INFORMATION pi;
	WCHAR param_name[24], *param_name_ptr;
	DWORD param, data_size, ExitCode;
	HANDLE h;
	int i, j, max, error;
	__int64 pipe;

	SvcStatusHandle = RegisterServiceCtrlHandlerEx(L"", HandlerEx, NULL);
	SetServiceStatus(SvcStatusHandle, &SvcStatus);

	if (dwArgc >= 4) {
		_snwprintf(cmd_line, _countof(cmd_line) - 1, L"aim_cli %s", lpszArgv[1]);
		if (CreateProcess(NULL, cmd_line, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
			if (lpszArgv[3][0]) _snwprintf(mount_point_txt, _countof(mount_point_txt) - 1, L"-m \"%s\" ", lpszArgv[3]);
			_snwprintf(cmd_line, _countof(cmd_line) - 1, L"aim_ll -a -t proxy %s%s", mount_point_txt, lpszArgv[2]);
			i = 0; do {
				Sleep(100);
				GetExitCodeProcess(pi.hProcess, &ExitCode);
				if (ExitCode != STILL_ACTIVE) {
					error = TRUE;
					break;
				}
			} while (i++ < 100 && (error = start_process(cmd_line, TRUE)));
		} else error = TRUE;

		h = OpenSemaphoreA(SEMAPHORE_MODIFY_STATE, FALSE, "Global\\MountImgSvcSema");
		ReleaseSemaphore(h, 1 + error, NULL);
		CloseHandle(h);
	}
	else
	{
		max = get_reg_max();
		for (i = 0; i <= max; i++) {
			param_name_ptr = param_name + _snwprintf(param_name, _countof(param_name), L"Im%d", i);
			wcscpy(param_name_ptr, L"FileName");
			data_size = sizeof(filename) - sizeof(WCHAR);
			if (RegQueryValueEx(registry_key, param_name, NULL, NULL, (void*)filename, &data_size) != ERROR_SUCCESS) continue;
			wcscpy(param_name_ptr, L"MountPoint");
			data_size = sizeof(drive) - sizeof(WCHAR);
			if (RegQueryValueEx(registry_key, param_name, NULL, NULL, (void*)drive, &data_size) != ERROR_SUCCESS) continue;
			wcscpy(param_name_ptr, L"Param");
			data_size = sizeof param;
			if (RegQueryValueEx(registry_key, param_name, NULL, NULL, (void*)&param, &data_size) != ERROR_SUCCESS) continue;

			pipe = _rdtsc();
			_snwprintf(cmd_line, _countof(cmd_line) - 1, L"aim_cli --name=AIM%llx --io=shm --filename=\"%s\" --%S", pipe, filename, ro_discutils_list[param & 1]);
			if (!CreateProcess(NULL, cmd_line, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) continue;
			if (drive[0]) _snwprintf(mount_point_txt, _countof(mount_point_txt) - 1, L"-m \"%s\" ", drive);
			_snwprintf(cmd_line, _countof(cmd_line) - 1, L"aim_ll -a -t proxy %s-o shm,%Cd,r%C,%S -f AIM%llx", mount_point_txt, dev_list[param >> 16], ro_list[param & 1], rm_list[(param >> 1) & 1], pipe);
			j = 0; do {
				Sleep(100);
				GetExitCodeProcess(pi.hProcess, &ExitCode);
				if (ExitCode != STILL_ACTIVE) break;
			} while (j++ < 100 && start_process(cmd_line, TRUE));
			CloseHandle(pi.hProcess);
			CloseHandle(pi.hThread);
		}
	}

	SvcStatus.dwCurrentState = SERVICE_STOPPED;
	SetServiceStatus(SvcStatusHandle, &SvcStatus);
}


int __stdcall wWinMain(HINSTANCE hinstance, HINSTANCE hPrevInstance, LPWSTR lpCmdLine, int nCmdShow)
{
	int argc;
	LPWSTR *argv;
	WCHAR *cmdline_ptr, *exe_path, *opt;
	HMODULE h_aimapi;
	HKEY h_key;
	SC_HANDLE h_scman;
	SERVICE_DESCRIPTION svc_description;
	WCHAR param_name[24], *param_name_ptr;
	_Bool svc_required = FALSE;
	DWORD data_size, net_release;
	int i, max;
	SERVICE_TABLE_ENTRY DispatchTable[] = {{L"", SvcMain}, {NULL, NULL}};

	cmdline_ptr = GetCommandLine();
	argv = CommandLineToArgvW(cmdline_ptr, &argc);

	if (RegCreateKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\AIM-tk", 0, NULL, REG_OPTION_NON_VOLATILE, KEY_ALL_ACCESS, NULL, &registry_key, NULL) != ERROR_SUCCESS)
		RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\AIM-tk", 0, KEY_QUERY_VALUE, &registry_key);
	GetModuleFileName(NULL, module_name, MAX_PATH);
	PathQuoteSpaces(module_name);

	if (argc > 1 && !wcscmp(argv[1], L"/SVC")) {
		StartServiceCtrlDispatcher(DispatchTable);
		ExitProcess(0);
	}

	if (argc <= 1 || wcscmp(argv[1], L"/UAC")) {
		// send non-elevated drive list to the elevated process
		_snwprintf(txt, _countof(txt) - 1, L"/UAC %d %s", GetLogicalDrives(), cmdline_ptr);
		ShellExecute(NULL, L"runas", argv[0], txt, NULL, SW_SHOWDEFAULT);
		ExitProcess(0);
	}

	// get registry values
	data_size = sizeof mount_point;
	RegQueryValueEx(registry_key, L"MountPoint", NULL, NULL, (void*)&mount_point, &data_size);
	data_size = sizeof mountdir;
	RegQueryValueEx(registry_key, L"MountDir", NULL, NULL, (void*)mountdir, &data_size);
	data_size = sizeof show_explorer;
	RegQueryValueEx(registry_key, L"ShowExplorer", NULL, NULL, (void*)&show_explorer, &data_size);

	if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\NET Framework Setup\\NDP\\v4\\Full", 0, KEY_QUERY_VALUE, &h_key) != ERROR_SUCCESS ||
		RegQueryValueExA(h_key, "Release", NULL, NULL, (void*)&net_release, &data_size) != ERROR_SUCCESS || net_release < 528040) {
		MessageBox(NULL, L"Error: .NET 4.8 is not installed.", L"AIM Toolkit", MB_ICONERROR);
		ExitProcess(1);
	}
	RegCloseKey(h_key);

	cmdline_ptr = L"";
	exe_path = argv[0];

	while (--argc > 0) {
		argv++;
		if (argv[0][0] == '/') {
			opt = argv[0] + 1;
			if (!wcscmp(opt, L"UAC")) {
				if (argc < 3) ExitProcess(1);
				mask0 = _wtoi(argv[1]);
				argc -= 2;
				argv += 2;
				continue;
			}
			if (!_wcsnicmp(opt, L"MP=", 3)) {
				opt += 3;
				if (*opt && opt[1] == ':' && !opt[2])
					cmdline_drive_letter = *opt & ~0x20;
				else {
					mount_point = TRUE;
					wcsncpy(mountdir, opt, _countof(mountdir) - 1);
				}
				continue;
			}
			if (!_wcsicmp(opt, L"RO")) {
				readonly = TRUE;
				continue;
			}
			if (!_wcsicmp(opt, L"REM")) {
				removable = TRUE;
				continue;
			}
			if (!_wcsicmp(opt, L"HD")) {
				cmdline_dev_type = 1;
				continue;
			}
			if (!_wcsicmp(opt, L"CD")) {
				cmdline_dev_type = 2;
				continue;
			}
			if (!_wcsicmp(opt, L"MOUNT")) {
				cmdline_mount = TRUE;
				continue;
			}
			if (!_wcsicmp(opt, L"H") || !wcscmp(opt, L"?")) {
				MessageBoxA(NULL, "MountImg.exe file_name [/MP=mount_point] [/RO] [/REM] [/HD | /CD] [/MOUNT]", "AIM Toolkit", MB_ICONINFORMATION);
				ExitProcess(0);
			}
		} else
			cmdline_ptr = argv[0];
	}

	wcsncpy(filename, cmdline_ptr, _countof(filename) - 1);

	hinst = GetModuleHandle(NULL);
	if (!(h_aimapi = LoadLibraryA("aimapi.dll")))
		MessageBoxA(NULL, "Warning: cannot find aimapi.dll.", "AIM Toolkit", MB_ICONWARNING);
	ImScsiOpenDeviceByMountPoint = (void*)GetProcAddress(h_aimapi, "ImScsiOpenDeviceByMountPoint");
	ImScsiGetDeviceNumbersForVolumeEx = (void*)GetProcAddress(h_aimapi, "ImScsiGetDeviceNumbersForVolumeEx");

	// create service
	h_scman = OpenSCManager(NULL, NULL, SC_MANAGER_CONNECT | SC_MANAGER_CREATE_SERVICE);
	h_svc = OpenService(h_scman, L"AIMtkImg", SERVICE_CHANGE_CONFIG | SERVICE_START | SERVICE_STOP | DELETE);
	wcscat(module_name, L" /SVC");
	if (h_svc)
		ChangeServiceConfig(h_svc, SERVICE_WIN32_OWN_PROCESS, SERVICE_NO_CHANGE, SERVICE_ERROR_NORMAL, module_name, NULL, NULL, L"phdskmnt\0", NULL, NULL, NULL);
	else {
		h_svc = CreateService(h_scman, L"AIMtkImg", L"AIM Toolkit Image File mounter", SERVICE_CHANGE_CONFIG | SERVICE_START | SERVICE_STOP | DELETE, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
							  module_name, NULL, NULL, L"phdskmnt\0", NULL, NULL);
		if (h_svc) {
			svc_description.lpDescription = L"Mounts image files at system startup.";
			ChangeServiceConfig2(h_svc, SERVICE_CONFIG_DESCRIPTION, &svc_description);
		} else
			MessageBox(NULL, t[ERR_6], L"AIM Toolkit", MB_ICONERROR);
	}

	PathRemoveFileSpec(exe_path);
	SetCurrentDirectory(exe_path);
	load_lang();
	DialogBox(hinst, L"MOUNT_DLG", NULL, DlgProc);

	// remove service if not required
	max = get_reg_max();
	for (i = 0; i <= max; i++) {
		param_name_ptr = param_name + _snwprintf(param_name, _countof(param_name), L"Im%d", i);
		wcscpy(param_name_ptr, L"FileName");
		if (RegQueryValueEx(registry_key, param_name, NULL, NULL, NULL, NULL) == ERROR_SUCCESS) {
			svc_required = TRUE;
			break;
		}
	}
	if (!svc_required) DeleteService(h_svc);
	CloseServiceHandle(h_svc);
	CloseServiceHandle(h_scman);

	RegCloseKey(registry_key);
	ExitProcess(0);
}
