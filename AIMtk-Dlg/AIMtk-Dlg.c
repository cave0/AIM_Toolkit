#define OEMRESOURCE
#include <windows.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <stdio.h>
#include <dbt.h>
#include "resource.h"
#pragma GCC diagnostic ignored "-Wunknown-pragmas"
#include "..\inc\common.h"
#include "..\inc\aimtk.h"

static HANDLE (WINAPI *ImScsiOpenScsiAdapter)(LPBYTE);
static HANDLE (WINAPI *ImScsiOpenDeviceByMountPoint)(LPCWSTR, DWORD);
static BOOL (WINAPI *ImScsiGetDeviceNumbersForVolumeEx)(HANDLE, PDEVICE_NUMBER, LPBYTE, DWORD, LPDWORD);
static BOOL (WINAPI *ImScsiGetDeviceNumberForDiskEx)(HANDLE, PDEVICE_NUMBER, LPBYTE);
static BOOL (WINAPI *ImScsiQueryDevice)(HANDLE, PIMSCSI_DEVICE_CONFIGURATION, ULONG);
static BOOL (WINAPI *ImScsiRemoveDeviceByNumber)(HWND, HANDLE, DEVICE_NUMBER);
static BOOL (WINAPI *ImScsiChangeFlags)(HWND, HANDLE, DEVICE_NUMBER, DWORD, DWORD);

#define IOCTL_DISK_SET_DISK_ATTRIBUTES CTL_CODE(IOCTL_DISK_BASE,0x003d,METHOD_BUFFERED,FILE_READ_ACCESS|FILE_WRITE_ACCESS)
typedef struct {DWORD Version; BOOLEAN Persist; BYTE Reserved1[3]; DWORDLONG Attributes; DWORDLONG AttributesMask; DWORD Reserved2[4];} SET_DISK_ATTRIBUTES;
#define DISK_ATTRIBUTE_OFFLINE 0x0000000000000001

static HINSTANCE hinst;
static HICON hIcon;
static HWND hwnd_status, save_hdlg;
static HKEY registry_key;
static HMODULE h_aimapi;
static RECT icon_coord = {};
static DWORD flag_to_set = 0, flags = 0;
static BOOL no_reg_write = FALSE, cdrom = FALSE, fixed = FALSE;
static volatile BOOL stop_lock = FALSE;
static struct {IMSCSI_DEVICE_CONFIGURATION idc; WCHAR buff[MAX_PATH + 8];} dev_config = {};
static DEVICE_NUMBER dn;
static VOLUME_DISK_EXTENTS vol_disk_extent;
static WCHAR *mount_point, *file_name = dev_config.idc.FileName;
static ITaskbarList3 *iTBL;
static PROCESS_INFORMATION pi = {};
static WCHAR path_with_bs[MAX_PATH + 2] = {};
static HANDLE h, h_adapter;


enum {
	TXT_1, TXT_2, TXT_3,
	RM_CTRL_1, RM_CTRL_2, RM_CTRL_3, RM_CTRL_4, RM_CTRL_5, RM_CTRL_6,
	MSG_1, MSG_2, MSG_3, MSG_4, MSG_5, MSG_6, MSG_7, MSG_8,
	RM_ERR_1, RM_ERR_2, RM_ERR_3, RM_ERR_4,
	CP_CTRL_1, CP_CTRL_2, CP_CTRL_3, CP_CTRL_4,
	F_TYPE_1, F_TYPE_2,
	CP_MSG_1, CP_MSG_2, CP_MSG_3, CP_MSG_4,
	CP_ERR_1, CP_ERR_2,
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

	if ((h = CreateFile(L"lang.txt", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL)) == INVALID_HANDLE_VALUE) return;
	GetFileSizeEx(h, &size);
	if (size.QuadPart > 1 << 17) {
		CloseHandle(h);
		return;
	}
	buf = VirtualAlloc(NULL, size.QuadPart + sizeof(WCHAR), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
	ReadFile(h, buf, size.LowPart, &dw, NULL);
	CloseHandle(h);
	if (!(current_str = wcsstr(buf, L"[AIMtk-Dlg]"))) return;
	wcstok(current_str, L"\r\n", &context);
	for (i = 0; i < NB_TXT; i++)
		t[i] = wcstok(NULL, L"\r\n", &context);
	size.LowPart /= sizeof(WCHAR);
	for (i = 0; i < size.LowPart; i++)
		if (buf[i] == '#') buf[i] = '\n';
}


static void error(HWND hDlg, WCHAR *txt)
{
	WCHAR *ptr, buf[512];

	FormatMessage(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS | FORMAT_MESSAGE_MAX_WIDTH_MASK, NULL, GetLastError(), 0, (LPTSTR)&ptr, 0, NULL);
	_snwprintf(buf, _countof(buf), L"%.200s\n\n(%.300s)", txt, ptr);
	MessageBox(hDlg, buf, L"AIM Toolkit", MB_ICONERROR);
}


static INT_PTR __stdcall StatusProc(HWND hDlg, UINT Msg, WPARAM wParam, LPARAM lParam)
{
	switch (Msg)
	{
		case WM_INITDIALOG:
			hwnd_status = GetDlgItem(hDlg, ID_TEXT1);
			return TRUE;

		default:
			return FALSE;
	}
}

static void draw_icon(HWND hDlg)
{
	PAINTSTRUCT paint;

	DrawIcon(BeginPaint(hDlg, &paint), icon_coord.left, icon_coord.top, hIcon);
	EndPaint(hDlg, &paint);
}

static INT_PTR __stdcall WarnProc(HWND hDlg, UINT Msg, WPARAM wParam, LPARAM lParam)
{
	switch (Msg)
	{
		case WM_INITDIALOG:
			SendMessage(hDlg, WM_SETICON, ICON_SMALL, (LPARAM)LoadImage(hinst, MAKEINTRESOURCE(1), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE));

			// set localized strings
			if (t[0]) {
				SetDlgItemText(hDlg, ID_TEXT1, t[flag_to_set == FLAG_ACCESS ? TXT_1 : TXT_2]);
				SetDlgItemText(hDlg, ID_CHECK1, t[RM_CTRL_1]);
				SetDlgItemText(hDlg, IDOK, t[RM_CTRL_3]);
				SetDlgItemText(hDlg, IDCANCEL, t[RM_CTRL_4]);
			} else
				SetDlgItemTextA(hDlg, ID_TEXT1, flag_to_set == FLAG_ACCESS ?
								"Warning: you don't have enough rights to properly dismount this volume.\nThe write buffers might not be flushed and therefore there is a risk of data loss.\n\nDo you still want to continue?" :
								"The volume is in use by another process and cannot be locked.\n\nIf all your data are saved, you can safely continue and the volume will be properly dismounted.\n\nDo you want to continue?");

			ShowWindow(GetDlgItem(hDlg, ID_CHECK1), !no_reg_write);

			hIcon = LoadImage(NULL, MAKEINTRESOURCE(OIC_WARNING), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE | LR_SHARED);
			icon_coord.left = 14;
			icon_coord.top = 18;
			MapDialogRect(hDlg, &icon_coord);
			SetFocus(GetDlgItem(hDlg, IDCANCEL));
			MessageBeep(MB_ICONWARNING);
			return FALSE;

		case WM_PAINT:
			draw_icon(hDlg);
			return TRUE;

		case WM_COMMAND:
			if (LOWORD(wParam) == IDOK) {
				if (IsDlgButtonChecked(hDlg, ID_CHECK1)) {
					flags |= flag_to_set;
					RegSetValueExA(registry_key, "DlgFlags", 0, REG_DWORD, (void*)&flags, sizeof(DWORD));
				}
				EndDialog(hDlg, 0);
			}
			if (LOWORD(wParam) == IDCANCEL)
				EndDialog(hDlg, 1);
			return TRUE;

		default:
			return FALSE;
	}
}

static INT_PTR __stdcall ImgModProc(HWND hDlg, UINT Msg, WPARAM wParam, LPARAM lParam)
{
	switch (Msg)
	{
		case WM_INITDIALOG:
			SendMessage(hDlg, WM_SETICON, ICON_SMALL, (LPARAM)LoadImage(hinst, MAKEINTRESOURCE(1), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE));

			// set localized strings
			if (t[0]) {
				SetDlgItemText(hDlg, ID_TEXT1, t[TXT_3]);
				SetDlgItemText(hDlg, ID_CHECK1, t[RM_CTRL_2]);
				SetDlgItemText(hDlg, IDCANCEL, t[RM_CTRL_4]);
				SetDlgItemText(hDlg, IDYES, t[RM_CTRL_5]);
				SetDlgItemText(hDlg, IDNO, t[RM_CTRL_6]);
			} else
				SetDlgItemTextA(hDlg, ID_TEXT1, "The virtual disk has been modified.\n\nDo you want to save it as an image file before removing it?");

			ShowWindow(GetDlgItem(hDlg, ID_CHECK1), !no_reg_write);

			hIcon = LoadImage(NULL, MAKEINTRESOURCE(OIC_NOTE), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE | LR_SHARED);
			icon_coord.left = 14;
			icon_coord.top = 17;
			MapDialogRect(hDlg, &icon_coord);
			SetFocus(GetDlgItem(hDlg, IDYES));
			return FALSE;

		case WM_PAINT:
			draw_icon(hDlg);
			return TRUE;

		case WM_COMMAND:
			switch (LOWORD(wParam)) {
				case IDYES: case IDNO:
					if (IsDlgButtonChecked(hDlg, ID_CHECK1)) {
						flags |= FLAG_IMG_MOD;
						RegSetValueExA(registry_key, "DlgFlags", 0, REG_DWORD, (void*)&flags, sizeof(DWORD));
					}
				case IDCANCEL:
					EndDialog(hDlg, LOWORD(wParam));
			}
			return TRUE;

		default:
			return FALSE;
	}
}


static DWORD __stdcall lock_attempt(LPVOID lpParam)
{
	DWORD data_size;
	WCHAR text[300];

	_snwprintf(text, _countof(text) - 1, t[CP_MSG_2] ? t[CP_MSG_2] : L"%s is in use by another process and cannot be locked.\nTherefore, it can be modified while copying.", mount_point);
	text[_countof(text) - 1] = 0;
	SetDlgItemText(save_hdlg, ID_TEXT2, text);
	_snwprintf(text, _countof(text) - 1, t[CP_MSG_1] ? t[CP_MSG_1] : L"%s locked and ready.", mount_point);

	do {
		if (DeviceIoControl(h, FSCTL_LOCK_VOLUME, NULL, 0, NULL, 0, &data_size, NULL)) {
			SetDlgItemText(save_hdlg, ID_TEXT2, text);
			break;
		}
		Sleep(500);
	} while (!stop_lock);

	return 0;
}

static void save_enable_controls(BOOL active)
{
	EnableWindow(GetDlgItem(save_hdlg, IDOK), active);
	EnableWindow(GetDlgItem(save_hdlg, ID_EDIT1), active);
	EnableWindow(GetDlgItem(save_hdlg, ID_PBUTTON1), active);
	EnableWindow(GetDlgItem(save_hdlg, ID_RB1), active);
	EnableWindow(GetDlgItem(save_hdlg, ID_RB2), active);
}

static DWORD __stdcall show_progress(LPVOID lpParam)
{
	DWORD read_size;
	WCHAR text[MAX_PATH + 100];
	char *p, out[MAX_PATH + 100];
	float f;

	text[_countof(text) - 1] = 0;
	while (ReadFile(lpParam, out, sizeof(out) - 1, &read_size, NULL)) {
		out[read_size] = 0;
		if (!strncmp(out, "Converting (", 12) && (p = strchr(&out[12], ' '))) {
			*(--p) = 0;
			_snwprintf(text, _countof(text) - 1, t[CP_MSG_3] ? t[CP_MSG_3] : L"Save of %s in progress... %S", mount_point, &out[12]);
			SetDlgItemText(save_hdlg, ID_TEXT2, text);
			*(--p) = 0;
			sscanf(&out[12], "%f", &f);
			iTBL->lpVtbl->SetProgressValue(iTBL, save_hdlg, (ULONGLONG)(f * 10), 1000);
		}
	}
	return 0;
}

static DWORD __stdcall write_img(LPVOID lpParam)
{
	DWORD exit_code;
	STARTUPINFO si = {sizeof si};
	SECURITY_ATTRIBUTES sa = {sizeof(SECURITY_ATTRIBUTES), NULL, TRUE};
	HANDLE stdout_r, stdout_w;
	WCHAR text[MAX_PATH + 100];

	CreatePipe(&stdout_r, &stdout_w, &sa, 0);
	si.hStdOutput = stdout_w;
	si.dwFlags = STARTF_USESTDHANDLES;
	if (cdrom) _snwprintf(text, _countof(text), L"aim_cli --device=\\\\?\\%s --saveas=\"%s\" --variant=%S", mount_point, file_name, fixed ? "fixed" : "dynamic");
	else _snwprintf(text, _countof(text), L"aim_cli --device=\\\\?\\PhysicalDrive%u --saveas=\"%s\" --variant=%S", vol_disk_extent.Extents[0].DiskNumber, file_name, fixed ? "fixed" : "dynamic");
	if (!CreateProcess(NULL, text, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
		error(save_hdlg, L"Error creating process.");
		goto err_save;
	}
	CreateThread(NULL, 0, show_progress, stdout_r, 0, NULL);
	WaitForSingleObject(pi.hProcess, INFINITE);
	GetExitCodeProcess(pi.hProcess, &exit_code);
	CloseHandle(pi.hProcess);
	pi.hProcess = NULL;
	CloseHandle(pi.hThread);
	CloseHandle(stdout_w);
	CloseHandle(stdout_r);
	iTBL->lpVtbl->SetProgressState(iTBL, save_hdlg, TBPF_NOPROGRESS);
	if (exit_code) {
		MessageBox(save_hdlg, L"Error. Please check the file extension and location.", L"AIM Toolkit", MB_ICONERROR);
		wcscat(file_name, L".txt");
		DeleteFile(file_name);
		goto err_save;
	}
	stop_lock = TRUE;
	CloseHandle(h);

	ImScsiChangeFlags(NULL, h_adapter, dn, IMSCSI_IMAGE_MODIFIED, 0);

	_snwprintf(text, _countof(text) - 1, t[CP_MSG_4] ? t[CP_MSG_4] : L"Volume %s successfully saved into %s.", mount_point, file_name);
	text[_countof(text) - 1] = 0;
	MessageBox(save_hdlg, text, L"AIM Toolkit", MB_ICONINFORMATION);
	wcscat(file_name, L".txt");
	DeleteFile(file_name);
	EndDialog(save_hdlg, 0);
	return 0;

err_save:
	save_enable_controls(TRUE);
	return 0;
}

static void NativePathToWin32(LPWSTR *Path)
{
    if (!wcsncmp(*Path, L"\\??\\", 4))
        (*Path)[1] = L'\\';
    else if (!wcsncmp(*Path, L"\\DosDevices\\", 12)) {
        (*Path) += 8;
        (*Path)[0] = L'\\';
        (*Path)[1] = L'\\';
        (*Path)[3] = L'?';
    } else return;

    if ((*Path)[4] && (*Path)[5] == L':')
        (*Path) += 4;
    else if (!wcsncmp(*Path, L"\\\\?\\UNC\\", 8)) {
        (*Path) += 6;
        (*Path)[0] = L'\\';
    }
}

static INT_PTR __stdcall SaveProc(HWND hDlg, UINT Msg, WPARAM wParam, LPARAM lParam)
{
	OPENFILENAME ofn;
	WCHAR text[300];

	switch (Msg)
	{
		case WM_INITDIALOG:
			SendMessage(hDlg, WM_SETICON, ICON_SMALL, (LPARAM)LoadImage(hinst, MAKEINTRESOURCE(1), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE));
			CoInitialize(NULL);
			CoCreateInstance(&CLSID_TaskbarList, NULL, CLSCTX_INPROC_SERVER, &IID_ITaskbarList3, (void**)&iTBL);

			// set localized strings
			if (t[0]) {
				SetDlgItemText(hDlg, ID_TITLE, t[CP_CTRL_1]);
				SetDlgItemText(hDlg, ID_TEXT1, t[CP_CTRL_2]);
				SetDlgItemText(hDlg, IDOK, t[CP_CTRL_3]);
				SetDlgItemText(hDlg, IDCANCEL, t[CP_CTRL_4]);
			}

			save_hdlg = hDlg;
			if (cdrom) SetDlgItemText(hDlg, ID_TEXT2, mount_point);
			else CreateThread(NULL, 0, lock_attempt, NULL, 0, NULL);

			SendMessage(GetDlgItem(hDlg, ID_EDIT1), EM_SETLIMITTEXT, MAX_PATH - 1, 0);
			if (IMSCSI_TYPE(dev_config.idc.Flags) != IMSCSI_TYPE_VM) dev_config.idc.FileNameLength = 0;
			dev_config.idc.FileName[dev_config.idc.FileNameLength / sizeof(WCHAR)] = 0;
			NativePathToWin32(&file_name);
			SetDlgItemText(hDlg, ID_EDIT1, file_name);

			CheckRadioButton(hDlg, ID_RB1, ID_RB2, ID_RB1);

			return TRUE;

		case WM_COMMAND:
			switch (LOWORD(wParam)) {
				case ID_EDIT1:
					if (HIWORD(wParam) == EN_CHANGE) {
						GetDlgItemText(hDlg, ID_EDIT1, file_name, MAX_PATH);
						EnableWindow(GetDlgItem(hDlg, IDOK), file_name[0]);
					}
					break;

				case ID_PBUTTON1:
					ZeroMemory(&ofn, sizeof ofn);
					ofn.lStructSize = sizeof ofn;
					ofn.hwndOwner = hDlg;
					ofn.lpstrFile = file_name;
					ofn.nMaxFile = MAX_PATH;
					ofn.Flags = OFN_OVERWRITEPROMPT;
					_snwprintf(text, _countof(text) - 1, L"%s (*.*)%c*.*%c", t[F_TYPE_2] ? t[F_TYPE_2] : L"All Files", 0, 0);
					text[_countof(text) - 1] = 0;
					ofn.lpstrDefExt = L"raw";
					if (cdrom) {
						_snwprintf(text, _countof(text) - 1, L"%s (*.iso)%c*.iso%c%s (*.*)%c*.*%c", t[F_TYPE_1] ? t[F_TYPE_1] : L"ISO Images", 0, 0, t[F_TYPE_2] ? t[F_TYPE_2] : L"All Files", 0, 0);
						ofn.lpstrDefExt = L"iso";
					}
					ofn.lpstrFilter = text;
					GetSaveFileName(&ofn);
					SetDlgItemText(hDlg, ID_EDIT1, file_name);
					break;

				case IDOK:
					fixed = IsDlgButtonChecked(hDlg, ID_RB2);
					save_enable_controls(FALSE);
					CreateThread(NULL, 0, write_img, NULL, 0, NULL);
					break;

				case IDCANCEL:
					if (pi.hProcess) TerminateProcess(pi.hProcess, 0);
					EndDialog(hDlg, 1);
			}

			return TRUE;

		default:
			return FALSE;
	}
}


int __stdcall wWinMain(HINSTANCE hinstance, HINSTANCE hPrevInstance, LPWSTR lpCmdLine, int nCmdShow)
{
	int argc;
	WCHAR **argv, *command_line;
	DWORD dw, access_list[] = {GENERIC_READ | GENERIC_WRITE, GENERIC_READ, FILE_READ_ATTRIBUTES, 0};
	DWORD_PTR dwp;
	DEV_BROADCAST_VOLUME dbv = {sizeof(DEV_BROADCAST_VOLUME), DBT_DEVTYP_VOLUME};
	SET_DISK_ATTRIBUTES disk_attrib = {sizeof(SET_DISK_ATTRIBUTES)};
	DEVICE_NUMBER dn_flush;
	BYTE port_number;
	int i, n_access;
	_Bool is_ramdisk;
	HANDLE f, h_flush;
	WCHAR txt[MAX_PATH + 30];

	command_line = GetCommandLine();
	argv = CommandLineToArgvW(command_line, &argc);
	if (argc < 3 || !argv[2][0]) ExitProcess(1);

	if (!(h_aimapi = LoadLibraryA("aimapi.dll"))) {
		error(NULL, L"Error: cannot find aimapi.dll.");
		ExitProcess(1);
	}
	ImScsiOpenDeviceByMountPoint = (void*)GetProcAddress(h_aimapi, "ImScsiOpenDeviceByMountPoint");
	ImScsiGetDeviceNumbersForVolumeEx = (void*)GetProcAddress(h_aimapi, "ImScsiGetDeviceNumbersForVolumeEx");
	ImScsiGetDeviceNumberForDiskEx = (void*)GetProcAddress(h_aimapi, "ImScsiGetDeviceNumberForDiskEx");
	ImScsiQueryDevice = (void*)GetProcAddress(h_aimapi, "ImScsiQueryDevice");
	ImScsiRemoveDeviceByNumber = (void*)GetProcAddress(h_aimapi, "ImScsiRemoveDeviceByNumber");
	ImScsiChangeFlags = (void*)GetProcAddress(h_aimapi, "ImScsiChangeFlags");
	ImScsiOpenScsiAdapter = (void*)GetProcAddress(h_aimapi, "ImScsiOpenScsiAdapter");

	h_adapter = ImScsiOpenScsiAdapter(NULL);

	hinst = GetModuleHandle(NULL);
	PathRemoveFileSpec(argv[0]);
	SetCurrentDirectory(argv[0]);
	load_lang();
	mount_point = argv[2];
	i = wcslen(mount_point) - 1;
	if (mount_point[i] == '\\') mount_point[i] = 0;
	_snwprintf(path_with_bs, _countof(path_with_bs) - 1, L"%s\\", mount_point);

	if (RegCreateKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\AIM-tk", 0, NULL, REG_OPTION_NON_VOLATILE, KEY_ALL_ACCESS, NULL, &registry_key, NULL) != ERROR_SUCCESS) {
		RegCreateKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\AIM-tk", 0, NULL, REG_OPTION_NON_VOLATILE, KEY_QUERY_VALUE, NULL, &registry_key, NULL);
		no_reg_write = TRUE;
	}
	dw = sizeof(DWORD);
	RegQueryValueExA(registry_key, "DlgFlags", NULL, NULL, (void*)&flags, &dw);


	if (!wcscmp(argv[1], L"RM")) {
		CreateDialog(hinst, L"STATUS_DLG", NULL, StatusProc);
		SetWindowText(hwnd_status, t[MSG_1]);
		for (n_access = 0; n_access < _countof(access_list); n_access++)
			if ((h = (HANDLE)ImScsiOpenDeviceByMountPoint(mount_point, access_list[n_access])) != INVALID_HANDLE_VALUE) break;
		if (h == INVALID_HANDLE_VALUE) {
			error(hwnd_status, t[RM_ERR_1] ? t[RM_ERR_1] : L"Cannot open device.");
			ExitProcess(1);
		}
		if (ImScsiGetDeviceNumbersForVolumeEx(h, &dn, &port_number, 1, &dw) || (GetLastError() == ERROR_INVALID_FUNCTION && ImScsiGetDeviceNumberForDiskEx(h, &dn, &port_number))) {
			dev_config.idc.DeviceNumber = dn;
			ImScsiQueryDevice(h_adapter, (IMSCSI_DEVICE_CONFIGURATION*)&dev_config, sizeof dev_config);
		} else {
			_snwprintf(txt, _countof(txt) - 1, t[RM_ERR_2] ? t[RM_ERR_2] : L"%s is not an AIM virtual disk.", mount_point);
			txt[_countof(txt) - 1] = 0;
			error(hwnd_status, txt);
			ExitProcess(1);
		}
		is_ramdisk = IMSCSI_TYPE(dev_config.idc.Flags) == IMSCSI_TYPE_VM || (IMSCSI_TYPE(dev_config.idc.Flags) == IMSCSI_TYPE_FILE && IMSCSI_FILE_TYPE(dev_config.idc.Flags) == IMSCSI_FILE_TYPE_AWEALLOC)
					 || !wcsncmp(file_name, L"\\BaseNamedObjects\\Global\\RamDyn", 31);
		if (n_access >= 2) {
			flag_to_set = FLAG_ACCESS;
			if (!(flags & FLAG_ACCESS) && !IMSCSI_READONLY(dev_config.idc.Flags) && !is_ramdisk)
				if (DialogBox(hinst, L"WARN_DLG", NULL, WarnProc)) ExitProcess(0);
		}

		SetWindowText(hwnd_status, t[MSG_2]);
		if (mount_point[1] == ':' && !mount_point[2]) {
			dbv.dbcv_unitmask = 1 << (mount_point[0] - 'A');
			SendMessageTimeout(HWND_BROADCAST, WM_DEVICECHANGE, DBT_DEVICEREMOVEPENDING, (LPARAM)&dbv, SMTO_BLOCK | SMTO_ABORTIFHUNG, 4000, &dwp);
		}

		SetWindowText(hwnd_status, t[MSG_3]);
		if ((f = FindFirstVolume(txt, _countof(txt))) != INVALID_HANDLE_VALUE) {
			do {
				txt[48] = 0;
				h_flush = CreateFile(txt, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
				if (ImScsiGetDeviceNumbersForVolumeEx(h_flush, &dn_flush, &port_number, 1, &dw) && dn_flush.LongNumber == dn.LongNumber)
					FlushFileBuffers(h_flush);
				CloseHandle(h_flush);
			} while (FindNextVolume(f, txt, _countof(txt)));
			FindVolumeClose(f);
		}

		SetWindowText(hwnd_status, t[MSG_4]);
		if (!DeviceIoControl(h, FSCTL_LOCK_VOLUME, NULL, 0, NULL, 0, &dw, NULL) && !(flags & FLAG_LOCK) && !flag_to_set) {
			flag_to_set = FLAG_LOCK;
			if (DialogBox(hinst, L"WARN_DLG", NULL, WarnProc)) ExitProcess(0);
		}

		SetWindowText(hwnd_status, t[MSG_5]);
		DeviceIoControl(h, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL, 0, &dw, NULL);

		DeviceIoControl(h, FSCTL_LOCK_VOLUME, NULL, 0, NULL, 0, &dw, NULL);
		if (!(flags & FLAG_IMG_MOD) && is_ramdisk && dev_config.idc.Flags & IMSCSI_IMAGE_MODIFIED)
			switch (DialogBox(hinst, L"IMGMOD_DLG", NULL, ImgModProc)) {
				case IDCANCEL:
					ExitProcess(0);
				case IDYES:
					cdrom = IMSCSI_DEVICE_TYPE(dev_config.idc.Flags) == IMSCSI_DEVICE_TYPE_CD;
					SetWindowText(hwnd_status, t[MSG_6]);
					if (!DeviceIoControl(h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, NULL, 0, &vol_disk_extent, sizeof vol_disk_extent, &dw, NULL)) {
						error(NULL, t[CP_ERR_2] ? t[CP_ERR_2] : L"Error retrieving volume properties.");
						ExitProcess(1);
					}
					if (DialogBox(hinst, L"SAVE_DLG", NULL, SaveProc)) ExitProcess(0);
			}

		SetWindowText(hwnd_status, t[MSG_7]);
		disk_attrib.AttributesMask = disk_attrib.Attributes = DISK_ATTRIBUTE_OFFLINE;
		if (!DeviceIoControl(h, IOCTL_DISK_SET_DISK_ATTRIBUTES, &disk_attrib, sizeof disk_attrib, NULL, 0, &dw, NULL) &&
			!DeviceIoControl(h, IOCTL_VOLUME_OFFLINE, NULL, 0, NULL, 0, &dw, NULL) &&
			DeviceIoControl(h, IOCTL_STORAGE_EJECT_MEDIA, NULL, 0, NULL, 0, &dw, NULL))
				goto remove_mount_point;

		if (!ImScsiRemoveDeviceByNumber(NULL, h_adapter, dn)) {
			error(hwnd_status, t[RM_ERR_3] ? t[RM_ERR_3] : L"Cannot remove device.");
			ExitProcess(1);
		}
		CloseHandle(h);

remove_mount_point:
		if (mount_point[1] != ':' || mount_point[2]) {
			SetWindowText(hwnd_status, t[MSG_8]);
			if (!DeleteVolumeMountPoint(path_with_bs)) {
				error(hwnd_status, t[RM_ERR_4] ? t[RM_ERR_4] : L"Cannot remove mount point.");
				ExitProcess(1);
			}
		}
		ExitProcess(0);
	}


	if (!wcscmp(argv[1], L"CP")) {
		switch (GetDriveType(path_with_bs)) {
			case DRIVE_REMOTE:
				error(NULL, t[CP_ERR_1] ? t[CP_ERR_1] : L"Unsupported drive type.");
				ExitProcess(1);
			case DRIVE_CDROM:
				cdrom = TRUE;
		}
		if ((h = (HANDLE)ImScsiOpenDeviceByMountPoint(mount_point, GENERIC_READ)) == INVALID_HANDLE_VALUE) {
			error(NULL, t[RM_ERR_1] ? t[RM_ERR_1] : L"Cannot open device.");
			ExitProcess(1);
		}
		if (ImScsiGetDeviceNumbersForVolumeEx(h, &dn, &port_number, 1, &dw)) {
			dev_config.idc.DeviceNumber = dn;
			ImScsiQueryDevice(h_adapter, (IMSCSI_DEVICE_CONFIGURATION*)&dev_config, sizeof dev_config);
		}
		if (!cdrom && !DeviceIoControl(h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, NULL, 0, &vol_disk_extent, sizeof vol_disk_extent, &dw, NULL)) {
			error(NULL, t[CP_ERR_2] ? t[CP_ERR_2] : L"Error retrieving volume properties.");
			ExitProcess(1);
		}
		ExitProcess(DialogBox(hinst, L"SAVE_DLG", NULL, SaveProc));
	}

	ExitProcess(0);
}
