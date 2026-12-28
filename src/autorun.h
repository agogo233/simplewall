// simplewall
// Copyright (c) 2021-2026 Henry++

#pragma once

#define APP_AUTORUN_NAME L"SimplewallAutostart"
#define APP_AUTORUN_DELAY L"PT10S"

HRESULT _app_autorun_enable (
	_In_opt_ HWND hwnd,
	_In_ BOOLEAN is_enable
);

BOOLEAN _app_autorun_isenabled ();

BOOLEAN _app_autorun_istaskexists ();

VOID _app_autorun_clearrunkey ();
