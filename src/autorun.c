// simplewall
// Copyright (c) 2021-2026 Henry++

#include "global.h"

VOID _app_autorun_clearrunkey ()
{
	HANDLE hkey;
	NTSTATUS status;

	status = _r_reg_openkey (HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_WRITE, &hkey);

	if (NT_SUCCESS (status))
	{
		_r_reg_deletevalue (hkey, _r_app_getname ());
		NtClose (hkey);
	}
}

HRESULT _app_autorun_enable (
	_In_opt_ HWND hwnd,
	_In_ BOOLEAN is_enable
)
{
	IActionCollection *action_collection = NULL;
	IRegistrationInfo *registration_info = NULL;
	IRegisteredTask *registered_task = NULL;
	ITaskDefinition *task_definition = NULL;
	ITaskSettings2 *task_settings2 = NULL;
	ITaskSettings *task_settings = NULL;
	ITaskService *task_service = NULL;
	ITaskFolder *task_folder = NULL;
	ITriggerCollection *trigger_collection = NULL;
	ITrigger *trigger = NULL;
	ILogonTrigger *logon_trigger = NULL;
	IExecAction *exec_action = NULL;
	IPrincipal *principal = NULL;
	IAction *action = NULL;
	VARIANT empty = {0};
	BSTR task_time_limit = NULL;
	BSTR task_delay = NULL;
	BSTR task_directory = NULL;
	BSTR task_author = NULL;
	BSTR task_name = NULL;
	BSTR task_path = NULL;
	BSTR task_args = NULL;
	BSTR task_url = NULL;
	HRESULT status;

	if (hwnd && is_enable)
	{
		if (!_r_path_issecurelocation (_r_sys_getimagepath ()))
		{
			if (!_r_show_confirmmessage (hwnd, APP_SECURITY_TITLE, APP_WARNING_UAC_TEXT, NULL, FALSE))
				return E_ABORT;
		}
	}

	status = CoCreateInstance (&CLSID_TaskScheduler, NULL, CLSCTX_INPROC_SERVER, &IID_ITaskService, &task_service);

	if (FAILED (status))
		goto CleanupExit;

	V_VT (&empty) = VT_NULL;

	status = ITaskService_Connect (task_service, empty, empty, empty, empty);

	if (FAILED (status))
		goto CleanupExit;

	status = ITaskService_GetFolder (task_service, NULL, &task_folder);

	if (FAILED (status))
		goto CleanupExit;

	task_name = SysAllocString (APP_AUTORUN_NAME);

	if (is_enable)
	{
		status = ITaskService_NewTask (task_service, 0, &task_definition);

		if (FAILED (status))
			goto CleanupExit;

		status = ITaskDefinition_get_RegistrationInfo (task_definition, &registration_info);

		if (FAILED (status))
			goto CleanupExit;

		task_author = SysAllocString (_r_app_getauthor ());
		task_url = SysAllocString (_r_app_getwebsite_url ());

		IRegistrationInfo_put_Author (registration_info, task_author);
		IRegistrationInfo_put_URI (registration_info, task_url);

		status = ITaskDefinition_get_Settings (task_definition, &task_settings);

		if (FAILED (status))
			goto CleanupExit;

		for (TASK_COMPATIBILITY i = TASK_COMPATIBILITY_V2_4; i != TASK_COMPATIBILITY_V1; --i)
		{
			status = ITaskSettings_put_Compatibility (task_settings, i);

			if (SUCCEEDED (status))
				break;
		}

		task_time_limit = SysAllocString (L"PT0S");
		task_delay = SysAllocString (APP_AUTORUN_DELAY);

		ITaskSettings_put_MultipleInstances (task_settings, TASK_INSTANCES_IGNORE_NEW);
		ITaskSettings_put_DisallowStartIfOnBatteries (task_settings, VARIANT_FALSE);
		ITaskSettings_put_StopIfGoingOnBatteries (task_settings, VARIANT_FALSE);
		ITaskSettings_put_ExecutionTimeLimit (task_settings, task_time_limit);
		ITaskSettings_put_AllowHardTerminate (task_settings, VARIANT_FALSE);
		ITaskSettings_put_StartWhenAvailable (task_settings, VARIANT_TRUE);
		ITaskSettings_put_AllowDemandStart (task_settings, VARIANT_TRUE);

		status = ITaskSettings_QueryInterface (task_settings, &IID_ITaskSettings2, &task_settings2);

		if (SUCCEEDED (status))
		{
			ITaskSettings2_put_UseUnifiedSchedulingEngine (task_settings2, VARIANT_TRUE);
			ITaskSettings2_put_DisallowStartOnRemoteAppSession (task_settings2, VARIANT_TRUE);

			ITaskSettings2_Release (task_settings2);
		}

		status = ITaskDefinition_get_Principal (task_definition, &principal);

		if (FAILED (status))
			goto CleanupExit;

		IPrincipal_put_RunLevel (principal, TASK_RUNLEVEL_HIGHEST);
		IPrincipal_put_LogonType (principal, TASK_LOGON_INTERACTIVE_TOKEN);

		status = ITaskDefinition_get_Triggers (task_definition, &trigger_collection);

		if (FAILED (status))
			goto CleanupExit;

		status = ITriggerCollection_Create (trigger_collection, TASK_TRIGGER_LOGON, &trigger);

		if (FAILED (status))
			goto CleanupExit;

		status = ITrigger_QueryInterface (trigger, &IID_ILogonTrigger, &logon_trigger);

		if (FAILED (status))
			goto CleanupExit;

		ILogonTrigger_put_Delay (logon_trigger, task_delay);

		status = ITaskDefinition_get_Actions (task_definition, &action_collection);

		if (FAILED (status))
			goto CleanupExit;

		status = IActionCollection_Create (action_collection, TASK_ACTION_EXEC, &action);

		if (FAILED (status))
			goto CleanupExit;

		status = IAction_QueryInterface (action, &IID_IExecAction, &exec_action);

		if (FAILED (status))
			goto CleanupExit;

		task_path = SysAllocString (_r_sys_getimagepath ());
		task_directory = SysAllocString (_r_app_getdirectory ()->buffer);

		// honor the "start minimized" setting instead of always minimizing on boot
		if (_r_config_getboolean_ex (L"IsStartMinimized", FALSE, NULL))
			task_args = SysAllocString (L"-minimized");

		IExecAction_put_Path (exec_action, task_path);
		IExecAction_put_WorkingDirectory (exec_action, task_directory);
		IExecAction_put_Arguments (exec_action, task_args);

		ITaskFolder_DeleteTask (task_folder, task_name, 0);

		status = ITaskFolder_RegisterTaskDefinition (
			task_folder,
			task_name,
			task_definition,
			TASK_CREATE_OR_UPDATE,
			empty,
			empty,
			TASK_LOGON_INTERACTIVE_TOKEN,
			empty,
			&registered_task
		);

		if (FAILED (status))
			goto CleanupExit;

		_app_autorun_clearrunkey ();

		_r_sys_registerrestart (FALSE);
	}
	else
	{
		status = ITaskFolder_GetTask (task_folder, task_name, &registered_task);

		if (SUCCEEDED (status))
		{
			status = ITaskFolder_DeleteTask (task_folder, task_name, 0);
		}
		else
		{
			// the task not existing is the requested state; do not report an error
			status = S_OK;
		}

		_app_autorun_clearrunkey ();

		_r_sys_registerrestart (TRUE);
	}

CleanupExit:

	if (task_name)
		SysFreeString (task_name);

	if (task_author)
		SysFreeString (task_author);

	if (task_url)
		SysFreeString (task_url);

	if (task_time_limit)
		SysFreeString (task_time_limit);

	if (task_delay)
		SysFreeString (task_delay);

	if (task_path)
		SysFreeString (task_path);

	if (task_directory)
		SysFreeString (task_directory);

	if (task_args)
		SysFreeString (task_args);

	if (registered_task)
		IRegisteredTask_Release (registered_task);

	if (exec_action)
		IExecAction_Release (exec_action);

	if (action)
		IAction_Release (action);

	if (action_collection)
		IActionCollection_Release (action_collection);

	if (logon_trigger)
		ILogonTrigger_Release (logon_trigger);

	if (trigger)
		ITrigger_Release (trigger);

	if (trigger_collection)
		ITriggerCollection_Release (trigger_collection);

	if (principal)
		IPrincipal_Release (principal);

	if (task_settings)
		ITaskSettings_Release (task_settings);

	if (registration_info)
		IRegistrationInfo_Release (registration_info);

	if (task_definition)
		ITaskDefinition_Release (task_definition);

	if (task_folder)
		ITaskFolder_Release (task_folder);

	if (task_service)
		ITaskService_Release (task_service);

	if (hwnd && FAILED (status))
		_r_show_errormessage (hwnd, L"Could not configure autostart task!", NULL, status, ET_WINDOWS);

	return status;
}

BOOLEAN _app_autorun_isenabled ()
{
	IRegisteredTask *registered_task = NULL;
	ITaskService *task_service = NULL;
	ITaskFolder *task_folder = NULL;
	VARIANT empty = {0};
	BSTR task_name = NULL;
	HRESULT status;

	status = CoCreateInstance (&CLSID_TaskScheduler, NULL, CLSCTX_INPROC_SERVER, &IID_ITaskService, &task_service);

	if (FAILED (status))
		goto CleanupExit;

	V_VT (&empty) = VT_NULL;

	status = ITaskService_Connect (task_service, empty, empty, empty, empty);

	if (FAILED (status))
		goto CleanupExit;

	status = ITaskService_GetFolder (task_service, NULL, &task_folder);

	if (FAILED (status))
		goto CleanupExit;

	task_name = SysAllocString (APP_AUTORUN_NAME);

	status = ITaskFolder_GetTask (task_folder, task_name, &registered_task);

	if (SUCCEEDED (status))
	{
		status = _r_skipuac_checkmodulepath (registered_task);
	}
	else
	{
		// versions before the scheduled-task autostart used a HKCU Run value;
		// report it as enabled so the ui can migrate or clear it
		status = _r_autorun_isenabled () ? S_OK : E_NOT_SET;
	}

CleanupExit:

	if (task_name)
		SysFreeString (task_name);

	if (registered_task)
		IRegisteredTask_Release (registered_task);

	if (task_folder)
		ITaskFolder_Release (task_folder);

	if (task_service)
		ITaskService_Release (task_service);

	return SUCCEEDED (status);
}

BOOLEAN _app_autorun_istaskexists ()
{
	IRegisteredTask *registered_task = NULL;
	ITaskService *task_service = NULL;
	ITaskFolder *task_folder = NULL;
	VARIANT empty = {0};
	BSTR task_name = NULL;
	BOOLEAN is_exists = FALSE;
	HRESULT status;

	status = CoCreateInstance (&CLSID_TaskScheduler, NULL, CLSCTX_INPROC_SERVER, &IID_ITaskService, &task_service);

	if (FAILED (status))
		goto CleanupExit;

	V_VT (&empty) = VT_NULL;

	status = ITaskService_Connect (task_service, empty, empty, empty, empty);

	if (FAILED (status))
		goto CleanupExit;

	status = ITaskService_GetFolder (task_service, NULL, &task_folder);

	if (FAILED (status))
		goto CleanupExit;

	task_name = SysAllocString (APP_AUTORUN_NAME);

	status = ITaskFolder_GetTask (task_folder, task_name, &registered_task);

	is_exists = SUCCEEDED (status);

CleanupExit:

	if (task_name)
		SysFreeString (task_name);

	if (registered_task)
		IRegisteredTask_Release (registered_task);

	if (task_folder)
		ITaskFolder_Release (task_folder);

	if (task_service)
		ITaskService_Release (task_service);

	return is_exists;
}
