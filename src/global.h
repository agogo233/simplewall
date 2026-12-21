// simplewall
// Copyright (c) 2016-2026 Henry++

#pragma once

#include "routine.h"

#define PR_SIZE_BUFFER_MAXIMUM (16 * 1024 * 1024)
#define GENERAL_ID 0x6E6574
#define INFOREDRAW_TIMER_ID (GENERAL_ID + 2)
#define INFOREDRAW_TIMEOUT 250
#define TRAY_ENSURE_TIMER_ID (GENERAL_ID + 3)
#define TRAY_ENSURE_TIMEOUT 2000
#define TRAY_ENSURE_MAX_RETRIES 10

// 4244/4013 remain suppressed: a batch of legacy integer-truncation and
// implicit-declaration sites exist across the codebase. 4047/4090 are
// enabled because they catch argument-order and const-qualifier mistakes
// (e.g. an HRESULT passed where a string pointer is expected).
#pragma warning(disable: 4244 4013)

#if !defined(IN6_IS_ADDR_ULA)
#define IN6_IS_ADDR_ULA(a) \
	(((a)->s6_addr[0] == 0xfd) || \
	 ((a)->s6_addr[0] == 0xfc))
#endif

typedef const R_STRINGREF* PCR_STRINGREF;

#include <winsock2.h>
#include <ws2ipdef.h>
#include <ws2tcpip.h>
#include <windns.h>
#include <mstcpip.h>
#include <iphlpapi.h>
#include <tcpestats.h>
#include <aclapi.h>
#include <dbt.h>
#include <fwpmu.h>
#include <mmsystem.h>
#include <netfw.h>
#include <shlguid.h>
#include <shobjidl.h>
#include <softpub.h>
#include <subauth.h>
#include <mscat.h>
#include <evntrace.h>
#include <evntcons.h>

#include "app.h"
#include "rapp.h"
#include "main.h"

#include "resource.h"

DECLSPEC_SELECTANY STATIC_DATA config = {0};
DECLSPEC_SELECTANY PROFILE_DATA profile_info = {0};

DECLSPEC_SELECTANY PR_HASHTABLE apps_table = NULL;
DECLSPEC_SELECTANY PR_LIST rules_list = NULL;
DECLSPEC_SELECTANY PR_HASHTABLE rules_config = NULL;
DECLSPEC_SELECTANY PR_HASHTABLE log_table = NULL;
DECLSPEC_SELECTANY PR_LIST autorules_list = NULL;

DECLSPEC_SELECTANY PR_HASHTABLE cache_information = NULL;
DECLSPEC_SELECTANY PR_HASHTABLE cache_resolution = NULL;

DECLSPEC_SELECTANY PR_HASHTABLE colors_table = NULL;

DECLSPEC_SELECTANY PR_ARRAY filter_ids = NULL;

DECLSPEC_SELECTANY R_QUEUED_LOCK lock_apps = PR_QUEUED_LOCK_INIT;
DECLSPEC_SELECTANY R_QUEUED_LOCK lock_autorules = PR_QUEUED_LOCK_INIT;
DECLSPEC_SELECTANY R_QUEUED_LOCK lock_apply = PR_QUEUED_LOCK_INIT;
DECLSPEC_SELECTANY R_QUEUED_LOCK lock_rules = PR_QUEUED_LOCK_INIT;
DECLSPEC_SELECTANY R_QUEUED_LOCK lock_rules_config = PR_QUEUED_LOCK_INIT;
DECLSPEC_SELECTANY R_QUEUED_LOCK lock_loglist = PR_QUEUED_LOCK_INIT;
DECLSPEC_SELECTANY R_QUEUED_LOCK lock_notify = PR_QUEUED_LOCK_INIT;
DECLSPEC_SELECTANY R_QUEUED_LOCK lock_notification_ref = PR_QUEUED_LOCK_INIT;
DECLSPEC_SELECTANY R_QUEUED_LOCK lock_profile = PR_QUEUED_LOCK_INIT;
DECLSPEC_SELECTANY R_QUEUED_LOCK lock_transaction = PR_QUEUED_LOCK_INIT;

DECLSPEC_SELECTANY R_QUEUED_LOCK lock_cache_information = PR_QUEUED_LOCK_INIT;
DECLSPEC_SELECTANY R_QUEUED_LOCK lock_cache_resolution = PR_QUEUED_LOCK_INIT;

DECLSPEC_SELECTANY R_WORKQUEUE file_queue = {0};
DECLSPEC_SELECTANY R_WORKQUEUE signature_queue = {0};
DECLSPEC_SELECTANY R_WORKQUEUE log_queue = {0};
DECLSPEC_SELECTANY R_WORKQUEUE resolver_queue = {0};
DECLSPEC_SELECTANY R_WORKQUEUE resolve_notify_queue = {0};
DECLSPEC_SELECTANY R_WORKQUEUE wfp_queue = {0};

DECLSPEC_SELECTANY R_FREE_LIST context_free_list = {0};
DECLSPEC_SELECTANY R_FREE_LIST listview_free_list = {0};

// timers array
DECLSPEC_SELECTANY const LONG64 timer_array[] =
{
	2LL * 60LL, // 2 min
	5LL * 60LL, // 5 min
	10LL * 60LL, // 10 min
	30LL * 60LL, // 30 min
	1LL * 3600LL, // 1 hour
	2LL * 3600LL, // 2 hour
	4LL * 3600LL, // 4 hour
	6LL * 3600LL, // 6 hour
	12LL * 3600LL, // 12 hour
	24LL * 3600LL // 24 hour
};

// dropped events callback subscription (win7+)
#if !defined(FWP_DIRECTION_IN)
#define FWP_DIRECTION_IN 0x00003900L
#endif // !FWP_DIRECTION_IN

#if !defined(FWP_DIRECTION_OUT)
#define FWP_DIRECTION_OUT 0x00003901L
#endif // !FWP_DIRECTION_OUT

#if !defined(FWP_DIRECTION_FORWARD)
#define FWP_DIRECTION_FORWARD 0x00003902L
#endif // !FWP_DIRECTION_FORWARD

#if !defined(FWP_DIRECTION_FORWARD2)
#define FWP_DIRECTION_FORWARD2 0x00003903L
#endif // !FWP_DIRECTION_FORWARD2

#define WM_NOTIFICATION (WM_APP + 21)
#define WM_NOTIFYINFO (WM_APP + 22)
#define WM_UPDATEINTERFACE (WM_APP + 23)
#define WM_QUEUEDREDRAW (WM_APP + 24)
#define WM_INSTALLFILTERS (WM_APP + 25)
#define WM_UPDATEAPPITEM (WM_APP + 26)

// Missing routine library functions (compatibility shims)
// note: a control id of zero means that the given window is the target itself
FORCEINLINE VOID _r_edit_setreadonly (
	_In_ HWND hwnd,
	_In_opt_ INT ctrl_id,
	_In_ BOOLEAN is_readonly
)
{
	_r_ctrl_setreadonly (hwnd, ctrl_id, is_readonly);
}

FORCEINLINE VOID _r_edit_setmargin (
	_In_ HWND hwnd,
	_In_opt_ INT ctrl_id,
	_In_ INT left_margin,
	_In_ INT right_margin
)
{
	_r_ctrl_settextmargin (hwnd, ctrl_id, left_margin, right_margin);
}

FORCEINLINE VOID _r_wnd_sendcommand (
	_In_ HWND hwnd,
	_In_ INT ctrl_id,
	_In_ LPARAM lparam
)
{
	_r_ctrl_sendcommand (hwnd, ctrl_id, lparam);
}

// The upstream sources call the two routines below with the description and
// the error code in swapped positions, while the pinned routine library has
// the error code before the description. Redirect the calls with adjusted
// arguments. note: the wrappers must be defined before the macros so their
// bodies call the original routines
FORCEINLINE VOID _r_log_compat (
	_In_ R_LOG_LEVEL log_level,
	_In_opt_ LPCGUID tray_guid,
	_In_ LPCWSTR title,
	_In_opt_ LPCWSTR description,
	_In_ LONG error_code
)
{
	_r_log (log_level, tray_guid, title, error_code, description);
}

#define _r_log _r_log_compat

FORCEINLINE NTSTATUS _r_show_errormessage_compat (
	_In_opt_ HWND hwnd,
	_In_opt_ LPCWSTR title,
	_In_opt_ LPCWSTR description,
	_In_ LONG error_code,
	_In_ R_ERROR_TYPE type
)
{
	return _r_show_errormessage (hwnd, title, error_code, description, type);
}

#define _r_show_errormessage _r_show_errormessage_compat

FORCEINLINE VOID _r_menu_addseparator (
	_In_ HMENU hmenu
)
{
	MENUITEMINFO mii = {0};
	mii.cbSize = sizeof (mii);
	mii.fMask = MIIM_FTYPE;
	mii.fType = MFT_SEPARATOR;
	InsertMenuItem (hmenu, GetMenuItemCount (hmenu), TRUE, &mii);
}

FORCEINLINE VOID _r_button_setcheck (
	_In_ HWND hwnd,
	_In_opt_ INT ctrl_id,
	_In_ BOOLEAN is_checked
)
{
	_r_ctrl_checkbutton (hwnd, ctrl_id, is_checked);
}

FORCEINLINE BOOLEAN _r_button_ischecked (
	_In_ HWND hwnd,
	_In_opt_ INT ctrl_id
)
{
	return _r_ctrl_isbuttonchecked (hwnd, ctrl_id);
}

FORCEINLINE BOOLEAN _r_fs_isexists (
	_In_ PR_STRINGREF path
)
{
	return _r_fs_exists (path);
}

FORCEINLINE BOOLEAN _r_obj_isbyteempty (
	_In_opt_ PR_BYTE string
)
{
	return (string == NULL || string->length == 0 || string->buffer == NULL || string->buffer[0] == ANSI_NULL);
}

FORCEINLINE BOOLEAN _r_toolbar_getidealsize (
	_In_ HWND hwnd,
	_In_opt_ INT ctrl_id,
	_In_ BOOLEAN is_vertical,
	_Out_ PSIZE out_size
)
{
	RtlZeroMemory (out_size, sizeof (SIZE));

	return !!_r_wnd_sendmessage (hwnd, ctrl_id, TB_GETIDEALSIZE, (WPARAM)is_vertical, (LPARAM)out_size);
}

FORCEINLINE VOID _r_toolbar_setpadding (
	_In_ HWND hwnd,
	_In_opt_ INT ctrl_id,
	_In_ INT padding_x,
	_In_ INT padding_y
)
{
	_r_wnd_sendmessage (hwnd, ctrl_id, TB_SETPADDING, 0, MAKELPARAM (padding_x, padding_y));
}

FORCEINLINE VOID _r_toolbar_setbuttonsize (
	_In_ HWND hwnd,
	_In_opt_ INT ctrl_id,
	_In_ INT button_width,
	_In_ INT button_height
)
{
	_r_wnd_sendmessage (hwnd, ctrl_id, TB_SETBUTTONSIZE, 0, MAKELPARAM (button_width, button_height));
}

FORCEINLINE BOOLEAN _r_rebar_getinfo (
	_In_ HWND hwnd,
	_In_opt_ INT ctrl_id,
	_In_ UINT_PTR band_index,
	_Inout_ PVOID rbi
)
{
	return !!_r_wnd_sendmessage (hwnd, ctrl_id, RB_GETBANDINFO, (WPARAM)band_index, (LPARAM)rbi);
}

FORCEINLINE VOID _r_rebar_setinfo (
	_In_ HWND hwnd,
	_In_opt_ INT ctrl_id,
	_In_ UINT_PTR band_index,
	_In_ PVOID rbi
)
{
	_r_wnd_sendmessage (hwnd, ctrl_id, RB_SETBANDINFO, (WPARAM)band_index, (LPARAM)rbi);
}

#include "autorun.h"
#include "controls.h"
#include "db.h"
#include "editor.h"
#include "helper.h"
#include "icons.h"
#include "listview.h"
#include "log.h"
#include "messages.h"
#include "network.h"
#include "notifications.h"
#include "packages.h"
#include "profile.h"
#include "search.h"
#include "security.h"
#include "timer.h"

FORCEINLINE VOID _r_listview_scroll (
	_In_ HWND hwnd,
	_In_opt_ INT ctrl_id,
	_In_ INT scroll_pos
)
{
	_r_listview_ensurevisible (hwnd, ctrl_id, scroll_pos);
}

FORCEINLINE NTSTATUS _r_sys_terminatethread (
	_In_ HANDLE hthread,
	_In_ NTSTATUS exit_code
)
{
	return NtTerminateThread (hthread, exit_code);
}

FORCEINLINE PLARGE_INTEGER _r_sys_gettimestamp (
	_In_ PLARGE_INTEGER li
)
{
	GetSystemTimeAsFileTime ((PFILETIME) li);
	return li;
}

FORCEINLINE HRESULT _r_imagelist_replace (
	_In_ HIMAGELIST himg,
	_In_ HBITMAP hbitmap,
	_In_opt_ HBITMAP hmask,
	_In_ INT index
)
{
	return ImageList_Replace (himg, index, hbitmap, hmask) ? S_OK : HRESULT_FROM_WIN32 (GetLastError ());
}

FORCEINLINE HRESULT _r_imagelist_setimagecount (
	_In_ HIMAGELIST himg,
	_In_ INT count
)
{
	return ImageList_SetImageCount (himg, count) ? S_OK : HRESULT_FROM_WIN32 (GetLastError ());
}

FORCEINLINE NTSTATUS _r_fs_createhardlink (
	_In_ PR_STRINGREF link_path,
	_In_ PR_STRINGREF target_path
)
{
	return CreateHardLinkW (link_path->buffer, target_path->buffer, NULL) ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

FORCEINLINE INT _r_button_isradiochecked (
	_In_ HWND hwnd,
	_In_ INT ctrl_id,
	_In_ INT last_ctrl_id
)
{
	return _r_ctrl_isradiochecked (hwnd, ctrl_id, last_ctrl_id);
}

FORCEINLINE HWND _r_tooltip_create (
	_In_ HWND hwnd
)
{
	return _r_ctrl_createtip (hwnd);
}

FORCEINLINE VOID _r_tooltip_settext (
	_In_ HWND hwnd_tooltip,
	_In_ HWND hwnd_parent,
	_In_ INT ctrl_id,
	_In_ LPWSTR text
)
{
	_r_ctrl_settiptext (hwnd_tooltip, hwnd_parent, ctrl_id, text);
}

FORCEINLINE VOID _r_button_checkradio (
	_In_ HWND hwnd,
	_In_ INT ctrl_id_first,
	_In_ INT ctrl_id_last,
	_In_ INT ctrl_id_check
)
{
	_r_ctrl_checkradio (hwnd, ctrl_id_first, ctrl_id_last, ctrl_id_check);
}

FORCEINLINE VOID _r_updown_setacceleration (
	_In_ HWND hwnd,
	_In_ INT ctrl_id,
	_In_ INT step
)
{
	_r_ctrl_setacceleration (hwnd, ctrl_id, (ULONG)step);
}

FORCEINLINE BOOLEAN _r_config_invertboolean (
	_In_ LPCWSTR key,
	_In_ BOOLEAN default_value,
	_In_opt_ LPCWSTR section
)
{
	BOOLEAN val = _r_config_getboolean_ex (key, default_value, section);
	_r_config_setboolean_ex (key, !val, section);
	return !val;
}

FORCEINLINE VOID _r_button_seticon (
	_In_ HWND hwnd,
	_In_ INT ctrl_id,
	_In_ HICON hicon
)
{
	_r_ctrl_seticon (hwnd, ctrl_id, hicon);
}

FORCEINLINE VOID _r_button_setmargins (
	_In_ HWND hwnd,
	_In_ INT ctrl_id,
	_In_ INT margins
)
{
	RECT rect = {margins, margins, margins, margins};

	_r_wnd_sendmessage (hwnd, ctrl_id, BCM_SETTEXTMARGIN, 0, (LPARAM)&rect);
}

FORCEINLINE VOID _r_sys_settimer (
	_In_ HWND hwnd,
	_In_ UINT_PTR event_id,
	_In_ UINT elapse,
	_In_opt_ TIMERPROC timerproc
)
{
	SetTimer (hwnd, event_id, elapse, timerproc);
}

FORCEINLINE INT _r_path_getdrivenumber (
	_In_ PR_STRINGREF path
)
{
	if (path->length >= 2 * sizeof (WCHAR) && path->buffer[1] == L':')
	{
		WCHAR c = path->buffer[0];
		if ((c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z'))
			return (c | 0x20) - L'a';
	}
	return INT_ERROR;
}

FORCEINLINE BOOLEAN _r_path_isnetwork (
	_In_ PR_STRINGREF path
)
{
	return (path->length >= 2 * sizeof (WCHAR) && path->buffer[0] == L'\\' && path->buffer[1] == L'\\');
}

#include "udpstats.h"
#include "uwp.h"
#include "wfp.h"
