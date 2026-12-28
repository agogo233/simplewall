// simplewall
// Copyright (c) 2016-2026 Henry++

#include "global.h"

VOID NTAPI _app_dereferenceapp (
	_In_ PVOID entry
)
{
	PITEM_APP ptr_item = (PITEM_APP)entry;

	if (ptr_item->display_name)
		_r_obj_dereference (ptr_item->display_name);

	if (ptr_item->original_path)
		_r_obj_dereference (ptr_item->original_path);

	if (ptr_item->notification)
		_r_obj_dereference (ptr_item->notification);

	if (ptr_item->short_name)
		_r_obj_dereference (ptr_item->short_name);

	if (ptr_item->real_path)
		_r_obj_dereference (ptr_item->real_path);

	if (ptr_item->guids)
		_r_obj_dereference (ptr_item->guids);
}

VOID NTAPI _app_dereferenceappinfo (
	_In_ PVOID entry
)
{
	PITEM_APP_INFO ptr_item = (PITEM_APP_INFO)entry;

	if (ptr_item->signature_info)
		_r_obj_dereference (ptr_item->signature_info);

	if (ptr_item->version_info)
		_r_obj_dereference (ptr_item->version_info);

	if (ptr_item->path)
		_r_obj_dereference (ptr_item->path);

	if (ptr_item->hsignature_event)
		NtClose (ptr_item->hsignature_event);
}

// optional NTFS USN query input (same layout as READ_FILE_USN_DATA)
typedef struct _APP_READ_FILE_USN_DATA
{
	USN LowUsn;
	USN HighUsn;
} APP_READ_FILE_USN_DATA, *PAPP_READ_FILE_USN_DATA;

typedef struct _APP_FILE_ID_INFORMATION
{
	UINT64 volume_serial;
	BYTE file_id[16];
} APP_FILE_ID_INFORMATION, *PAPP_FILE_ID_INFORMATION;

typedef struct _USN_CACHE_ENTRY
{
	UINT64 volume_serial;
	BOOLEAN is_known;
	BOOLEAN is_supported;
} USN_CACHE_ENTRY, *PUSN_CACHE_ENTRY;

static R_QUEUED_LOCK lock_usn_cache = PR_QUEUED_LOCK_INIT;
static USN_CACHE_ENTRY usn_cache[16] = {0};

static BOOLEAN _app_usn_cache_get (
	_In_ UINT64 volume_serial,
	_Out_ PBOOLEAN out_known
)
{
	BOOLEAN is_supported = FALSE;

	*out_known = FALSE;

	if (!volume_serial)
		return FALSE;

	_r_queuedlock_acquireshared (&lock_usn_cache);

	for (ULONG_PTR i = 0; i < RTL_NUMBER_OF (usn_cache); i++)
	{
		if (usn_cache[i].is_known && usn_cache[i].volume_serial == volume_serial)
		{
			*out_known = TRUE;
			is_supported = usn_cache[i].is_supported;

			break;
		}
	}

	_r_queuedlock_releaseshared (&lock_usn_cache);

	return is_supported;
}

static VOID _app_usn_cache_set (
	_In_ UINT64 volume_serial,
	_In_ BOOLEAN is_supported
)
{
	ULONG_PTR free_index = SIZE_MAX;

	if (!volume_serial)
		return;

	_r_queuedlock_acquireexclusive (&lock_usn_cache);

	for (ULONG_PTR i = 0; i < RTL_NUMBER_OF (usn_cache); i++)
	{
		if (usn_cache[i].is_known && usn_cache[i].volume_serial == volume_serial)
		{
			usn_cache[i].is_supported = is_supported;

			_r_queuedlock_releaseexclusive (&lock_usn_cache);

			return;
		}

		if (!usn_cache[i].is_known && free_index == SIZE_MAX)
			free_index = i;
	}

	if (free_index == SIZE_MAX)
		free_index = volume_serial % RTL_NUMBER_OF (usn_cache);

	usn_cache[free_index].volume_serial = volume_serial;
	usn_cache[free_index].is_supported = is_supported;
	usn_cache[free_index].is_known = TRUE;

	_r_queuedlock_releaseexclusive (&lock_usn_cache);
}

// opens metadata only (no file content read) and returns the change fingerprint.
static BOOLEAN _app_get_file_identity (
	_In_ HANDLE hfile,
	_Out_ PFILE_IDENTITY identity
)
{
	FILE_BASIC_INFORMATION basic_info = {0};
	BY_HANDLE_FILE_INFORMATION file_info = {0};
	APP_FILE_ID_INFORMATION file_id_info = {0};
	IO_STATUS_BLOCK isb;
	NTSTATUS status;

	RtlZeroMemory (identity, sizeof (FILE_IDENTITY));

	status = NtQueryInformationFile (hfile, &isb, &basic_info, sizeof (basic_info), FileBasicInformation);

	if (!NT_SUCCESS (status))
		return FALSE;

	if (!NT_SUCCESS (_r_fs_getsize2 (NULL, hfile, &identity->file_size)))
		return FALSE;

	identity->creation_time = (UINT64)basic_info.CreationTime.QuadPart;
	identity->last_write_time = (UINT64)basic_info.LastWriteTime.QuadPart;
	identity->change_time = (UINT64)basic_info.ChangeTime.QuadPart;

	if (GetFileInformationByHandle (hfile, &file_info))
	{
		identity->volume_serial = file_info.dwVolumeSerialNumber;
		identity->file_id_low = file_info.nFileIndexLow;
		identity->file_id_high = file_info.nFileIndexHigh;
		identity->has_file_id = TRUE;
	}

	if (NT_SUCCESS (NtQueryInformationFile (hfile, &isb, &file_id_info, sizeof (file_id_info), FileIdInformation)))
	{
		identity->volume_serial = file_id_info.volume_serial;

		RtlCopyMemory (&identity->file_id_low, file_id_info.file_id, sizeof (UINT64));
		RtlCopyMemory (&identity->file_id_high, file_id_info.file_id + sizeof (UINT64), sizeof (UINT64));

		identity->has_file_id = TRUE;
	}

	if (identity->volume_serial)
	{
		UINT64 usn_buffer[0x1000 / sizeof (UINT64)];
		APP_READ_FILE_USN_DATA usn_query = {0, 0x7FFFFFFFFFFFFFFFLL};
		DWORD bytes_returned = 0;
		DWORD error_code = ERROR_SUCCESS;
		BOOLEAN is_known = FALSE;
		BOOLEAN is_supported;
		BOOLEAN is_success = FALSE;

		is_supported = _app_usn_cache_get (identity->volume_serial, &is_known);

		if (!is_known || is_supported)
		{
			if (DeviceIoControl (
				hfile,
				FSCTL_READ_FILE_USN_DATA,
				&usn_query,
				sizeof (usn_query),
				usn_buffer,
				sizeof (usn_buffer),
				&bytes_returned,
				NULL
			))
			{
				is_success = TRUE;
			}
			else if (DeviceIoControl (
				hfile,
				FSCTL_READ_FILE_USN_DATA,
				NULL,
				0,
				usn_buffer,
				sizeof (usn_buffer),
				&bytes_returned,
				NULL
			))
			{
				is_success = TRUE;
			}

			if (!is_success)
				error_code = GetLastError ();

			if (is_success)
			{
				if (bytes_returned >= sizeof (USN_RECORD_V2))
				{
					PUSN_RECORD_V2 usn_record = (PUSN_RECORD_V2)usn_buffer;

					if (usn_record->MajorVersion == 2 &&
						usn_record->RecordLength >= sizeof (USN_RECORD_V2) &&
						usn_record->RecordLength <= bytes_returned)
					{
						identity->file_usn = usn_record->Usn;
						identity->has_usn = TRUE;

						if (!is_known)
							_app_usn_cache_set (identity->volume_serial, TRUE);
					}
				}

				// a successful call with an unusable record is not proof that the
				// volume lacks USN support; keep it unproven and probe again next
				// time instead of permanently caching FALSE
			}
			else if (!is_known)
			{
				// permanent fallback only for filesystems/volumes without USN support;
				// transient errors are retried on the next identity probe
				if (error_code == ERROR_INVALID_FUNCTION ||
					error_code == ERROR_NOT_SUPPORTED ||
					error_code == ERROR_INVALID_PARAMETER ||
					error_code == ERROR_INVALID_LEVEL)
				{
					_app_usn_cache_set (identity->volume_serial, FALSE);
				}
			}
		}
	}

	return TRUE;
}

static BOOLEAN _app_file_identity_equal (
	_In_ const FILE_IDENTITY* identity1,
	_In_ const FILE_IDENTITY* identity2
)
{
	if (identity1->file_size != identity2->file_size ||
		identity1->creation_time != identity2->creation_time ||
		identity1->last_write_time != identity2->last_write_time ||
		identity1->change_time != identity2->change_time)
	{
		return FALSE;
	}

	if (identity1->has_file_id != identity2->has_file_id)
		return FALSE;

	if (identity1->has_file_id &&
		(identity1->volume_serial != identity2->volume_serial ||
			identity1->file_id_low != identity2->file_id_low ||
			identity1->file_id_high != identity2->file_id_high))
	{
		return FALSE;
	}

	if (identity1->has_usn != identity2->has_usn)
		return FALSE;

	if (identity1->has_usn && identity1->file_usn != identity2->file_usn)
		return FALSE;

	return TRUE;
}

VOID NTAPI _app_dereferenceruleconfig (
	_In_ PVOID entry
)
{
	PITEM_RULE_CONFIG ptr_item = (PITEM_RULE_CONFIG)entry;

	if (ptr_item->name)
		_r_obj_dereference (ptr_item->name);

	if (ptr_item->apps)
		_r_obj_dereference (ptr_item->apps);
}

VOID NTAPI _app_dereferencelog (
	_In_ PVOID entry
)
{
	PITEM_LOG ptr_item = (PITEM_LOG)entry;

	if (ptr_item->remote_host_str)
		_r_obj_dereference (ptr_item->remote_host_str);

	if (ptr_item->local_host_str)
		_r_obj_dereference (ptr_item->local_host_str);

	if (ptr_item->remote_addr_str)
		_r_obj_dereference (ptr_item->remote_addr_str);

	if (ptr_item->local_addr_str)
		_r_obj_dereference (ptr_item->local_addr_str);

	if (ptr_item->protocol_str)
		_r_obj_dereference (ptr_item->protocol_str);

	if (ptr_item->filter_name)
		_r_obj_dereference (ptr_item->filter_name);

	if (ptr_item->layer_name)

		_r_obj_dereference (ptr_item->layer_name);

	if (ptr_item->username)
		_r_obj_dereference (ptr_item->username);

	if (ptr_item->path)
		_r_obj_dereference (ptr_item->path);
}

VOID NTAPI _app_dereferencenetwork (
	_In_ PVOID entry
)
{
	PITEM_NETWORK ptr_item = (PITEM_NETWORK)entry;

	if (ptr_item->remote_host_str)
		_r_obj_dereference (ptr_item->remote_host_str);

	if (ptr_item->local_host_str)
		_r_obj_dereference (ptr_item->local_host_str);

	if (ptr_item->remote_addr_str)
		_r_obj_dereference (ptr_item->remote_addr_str);

	if (ptr_item->local_addr_str)
		_r_obj_dereference (ptr_item->local_addr_str);

	if (ptr_item->protocol_str)
		_r_obj_dereference (ptr_item->protocol_str);

	if (ptr_item->path)
		_r_obj_dereference (ptr_item->path);
}

VOID NTAPI _app_dereferencerule (
	_In_ PVOID entry
)
{
	PITEM_RULE ptr_item = (PITEM_RULE)entry;

	if (ptr_item->protocol_str)
		_r_obj_dereference (ptr_item->protocol_str);

	if (ptr_item->rule_remote)
		_r_obj_dereference (ptr_item->rule_remote);

	if (ptr_item->rule_local)
		_r_obj_dereference (ptr_item->rule_local);

	if (ptr_item->guids)
		_r_obj_dereference (ptr_item->guids);

	if (ptr_item->apps)
		_r_obj_dereference (ptr_item->apps);

	if (ptr_item->name)
		_r_obj_dereference (ptr_item->name);
}

VOID _app_addcachetable (
	_Inout_ PR_HASHTABLE hashtable,
	_In_ ULONG hash_code,
	_In_ PR_QUEUED_LOCK spin_lock,
	_In_opt_ PVOID string
)
{
	BOOLEAN is_exceed;

	// check overflow and do nothing
	_r_queuedlock_acquireshared (spin_lock);
	is_exceed = (_r_obj_gethashtablesize (hashtable) >= MAP_CACHE_MAX);
	_r_queuedlock_releaseshared (spin_lock);

	if (is_exceed)
		return;

	_r_queuedlock_acquireexclusive (spin_lock);
	_r_obj_addhashtablepointer (hashtable, hash_code, string);
	_r_queuedlock_releaseexclusive (spin_lock);
}

BOOLEAN _app_checkipisnotlocal (
	_In_ ADDRESS_FAMILY af,
	_In_ LPCVOID address
)
{
	PIN6_ADDR p6addr;
	PIN_ADDR p4addr;

	switch (af)
	{
		case AF_INET:
		{
			p4addr = (const PIN_ADDR)address;

			if (IN4_IS_ADDR_UNSPECIFIED (p4addr) || IN4_IS_ADDR_LOOPBACK (p4addr) || IN4_IS_ADDR_RFC1918 (p4addr))
				return FALSE;

			return TRUE;
		}

		case AF_INET6:
		{
			p6addr = (const PIN6_ADDR)address;

			if (IN6_IS_ADDR_UNSPECIFIED (p6addr) || IN6_IS_ADDR_LOOPBACK (p6addr) || IN6_IS_ADDR_LINKLOCAL (p6addr) || IN6_IS_ADDR_SITELOCAL (p6addr) || IN6_IS_ADDR_ULA (p6addr))
				return FALSE;

			return TRUE;
		}

		default:
		{
			return FALSE; // unknown address family
		}
	}
}

BOOLEAN _app_getcachetable (
	_Inout_ PR_HASHTABLE cache_table,
	_In_ ULONG hash_code,
	_In_ PR_QUEUED_LOCK spin_lock,
	_Out_ PR_STRING_PTR string
)
{
	PR_OBJECT_POINTER object_ptr;

	_r_queuedlock_acquireshared (spin_lock);
	object_ptr = (PR_OBJECT_POINTER)_r_obj_findhashtable (cache_table, hash_code);
	_r_queuedlock_releaseshared (spin_lock);

	if (object_ptr && object_ptr->object_body)
	{
		*string = _r_obj_reference (object_ptr->object_body);

		return TRUE;
	}

	*string = NULL;

	return FALSE;
}

PR_STRING _app_formatarpa (
	_In_ ADDRESS_FAMILY af,
	_In_ LPCVOID address
)
{
	R_STRINGBUILDER formatted_address;
	PIN6_ADDR p6addr;
	PIN_ADDR p4addr;

	_r_obj_initializestringbuilder (&formatted_address, 0);

	switch (af)
	{
		case AF_INET:
		{
			p4addr = (const PIN_ADDR)address;

			_r_obj_appendstringbuilderformat (&formatted_address, L"%hhu.%hhu.%hhu.%hhu.%s", p4addr->s_impno, p4addr->s_lh, p4addr->s_host, p4addr->s_net, DNS_IP4_REVERSE_DOMAIN_STRING);

			break;
		}

		case AF_INET6:
		{
			p6addr = (const PIN6_ADDR)address;

			for (LONG i = sizeof (IN6_ADDR) - 1; i >= 0; i--)
			{
				_r_obj_appendstringbuilderformat (&formatted_address, L"%hhx.%hhx.", p6addr->s6_addr[i] & 0xF, (p6addr->s6_addr[i] >> 4) & 0xF);
			}

			_r_obj_appendstringbuilder (&formatted_address, DNS_IP6_REVERSE_DOMAIN_STRING);

			break;
		}

		default:
		{
			_r_obj_appendstringbuilderformat (&formatted_address, L"<unknown address family %d>", af);
			break;
		}
	}

	return _r_obj_finalstringbuilder (&formatted_address);
}

_Ret_maybenull_
PR_STRING _app_formataddress (
	_In_ ADDRESS_FAMILY af,
	_In_ UINT8 proto,
	_In_ LPCVOID address,
	_In_opt_ UINT16 port,
	_In_ ULONG flags
)
{
	WCHAR addr_str[DNS_MAX_NAME_BUFFER_LENGTH];
	R_STRINGBUILDER formatted_address;
	LPCWSTR string;
	NTSTATUS status;

	_r_obj_initializestringbuilder (&formatted_address, 0);

	if (flags & FMTADDR_USE_PROTOCOL)
	{
		string = _app_db_getprotoname (proto, af, NULL);

		if (string)
		{
			_r_obj_appendstringbuilder (&formatted_address, string);
			_r_obj_appendstringbuilder (&formatted_address, L"://");
		}
	}

	status = _app_formatip (addr_str, RTL_NUMBER_OF (addr_str), af, address, !!(flags & FMTADDR_AS_RULE));

	if (NT_SUCCESS (status))
	{
		if (af == AF_INET6 && port)
		{
			_r_obj_appendstringbuilderformat (&formatted_address, L"[%s]", addr_str);
		}
		else
		{
			_r_obj_appendstringbuilder (&formatted_address, addr_str);
		}
	}

	if (port && !(flags & FMTADDR_USE_PROTOCOL))
	{
		_r_obj_appendstringbuilderformat (&formatted_address, NT_SUCCESS (status) ? L":%" TEXT (PRIu16) : L"%" TEXT (PRIu16), port);

		status = STATUS_SUCCESS;
	}

	if (NT_SUCCESS (status))
		return _r_obj_finalstringbuilder (&formatted_address);

	_r_obj_deletestringbuilder (&formatted_address);

	return NULL;
}

PR_STRING _app_formataddress_interlocked (
	_In_ volatile PVOID_PTR string,
	_In_ ADDRESS_FAMILY af,
	_In_ LPCVOID address
)
{
	PR_STRING current_string, new_string;

	current_string = (PR_STRING)_InterlockedCompareExchangePointer (string, NULL, NULL);

	if (current_string)
		return current_string;

	new_string = _app_formataddress (af, 0, address, 0, 0);

	current_string = (PR_STRING)_InterlockedCompareExchangePointer (string, new_string, NULL);

	if (!current_string)
	{
		current_string = new_string;
	}
	else
	{
		if (new_string)
			_r_obj_dereference (new_string);
	}

	return current_string;
}

_Success_ (NT_SUCCESS (return))
NTSTATUS _app_formatip (
	_Out_writes_to_ (buffer_length, buffer_length) LPWSTR buffer,
	_In_ ULONG buffer_length,
	_In_ ADDRESS_FAMILY af,
	_In_ LPCVOID address,
	_In_ BOOLEAN is_checkempty
)
{
	PIN6_ADDR p6addr;
	PIN_ADDR p4addr;

	RtlZeroMemory (buffer, buffer_length * sizeof (WCHAR));

	switch (af)
	{
		case AF_INET:
		{
			p4addr = (const PIN_ADDR)address;

			if (is_checkempty)
			{
				if (IN4_IS_ADDR_UNSPECIFIED (p4addr))
					return STATUS_INVALID_ADDRESS_COMPONENT;
			}

			return RtlIpv4AddressToStringExW (p4addr, 0, buffer, &buffer_length);
		}

		case AF_INET6:
		{
			p6addr = (const PIN6_ADDR)address;

			if (is_checkempty)
			{
				if (IN6_IS_ADDR_UNSPECIFIED (p6addr))
					return STATUS_INVALID_ADDRESS_COMPONENT;
			}

			return RtlIpv6AddressToStringExW (p6addr, 0, 0, buffer, &buffer_length);
		}

		default:
		{
			return STATUS_INVALID_PARAMETER; // unknown address family
		}
	}
}

PR_STRING _app_formatport (
	_In_ UINT16 port,
	_In_ UINT8 proto
)
{
	LPCWSTR service_string;

	service_string = _app_db_getservicename (port, proto);

	if (service_string)
		return _r_format_string (L"%" TEXT (PRIu16) L" (%s)", port, service_string);

	return _r_format_string (L"%" TEXT (PRIu16), port);
}

_Ret_maybenull_
PITEM_APP_INFO _app_getappinfobyhash2 (
	_In_ ULONG app_hash
)
{
	PITEM_APP_INFO ptr_app_info;

	_r_queuedlock_acquireshared (&lock_cache_information);
	ptr_app_info = (PITEM_APP_INFO)_r_obj_findhashtablepointer (cache_information, app_hash);
	_r_queuedlock_releaseshared (&lock_cache_information);

	return ptr_app_info;
}

_Success_ (return)
BOOLEAN _app_getappinfoparam2 (
	_In_ ULONG app_hash,
	_In_opt_ INT listview_id,
	_In_ ENUM_INFO_DATA2 info_data,
	_Out_writes_bytes_all_ (length) PVOID buffer,
	_In_ ULONG_PTR length
)
{
	PITEM_APP_INFO ptr_app_info;

	ptr_app_info = _app_getappinfobyhash2 (app_hash);

	switch (info_data)
	{
		case INFO_ICON_ID:
		{
			LONG icon_id = 0;

			if (length != sizeof (LONG))
			{
				if (ptr_app_info)
					_r_obj_dereference (ptr_app_info);

				return FALSE;
			}

			if (ptr_app_info)
				icon_id = ptr_app_info->icon_id;

			if (!icon_id)
				icon_id = _app_icons_getdefaultapp_id ((listview_id == IDC_APPS_UWP) ? DATA_APP_UWP : DATA_APP_REGULAR);

			if (icon_id)
			{
				RtlCopyMemory (buffer, &icon_id, length);

				if (ptr_app_info)
					_r_obj_dereference (ptr_app_info);

				return TRUE;
			}

			break;
		}

		case INFO_SIGNATURE_STRING:
		{
			PVOID ptr;
			BOOLEAN is_found = FALSE;

			if (length != sizeof (PVOID))
			{
				if (ptr_app_info)
					_r_obj_dereference (ptr_app_info);

				return FALSE;
			}

			if (ptr_app_info)
			{
				_r_queuedlock_acquireshared (&lock_cache_information);

				if (!_r_obj_isstringempty (ptr_app_info->signature_info))
				{
					ptr = _r_obj_reference (ptr_app_info->signature_info);

					RtlCopyMemory (buffer, &ptr, length);

					is_found = TRUE;
				}

				_r_queuedlock_releaseshared (&lock_cache_information);

				_r_obj_dereference (ptr_app_info);

				if (is_found)
					return TRUE;
			}

			return FALSE;
		}

		case INFO_VERSION_STRING:
		{
			PVOID ptr;

			if (length != sizeof (PVOID))
			{
				if (ptr_app_info)
					_r_obj_dereference (ptr_app_info);

				return FALSE;
			}

			if (ptr_app_info)
			{
				_r_queuedlock_acquireshared (&lock_cache_information);

				if (!_r_obj_isstringempty (ptr_app_info->version_info))
				{
					ptr = _r_obj_reference (ptr_app_info->version_info);

					RtlCopyMemory (buffer, &ptr, length);

					_r_queuedlock_releaseshared (&lock_cache_information);

					_r_obj_dereference (ptr_app_info);

					return TRUE;
				}

				_r_queuedlock_releaseshared (&lock_cache_information);
			}

			break;
		}
	}

	if (ptr_app_info)
		_r_obj_dereference (ptr_app_info);

	return FALSE;
}

BOOLEAN _app_isappsigned (
	_In_ ULONG app_hash
)
{
	ENUM_SIGNATURE_STATE state;

	if (!_r_config_getboolean_ex(L"IsCertificatesEnabled", TRUE, NULL))
		return FALSE;

	state = _app_getsignaturestate (app_hash);

	if (state != SIGNATURE_QUEUED && state != SIGNATURE_VERIFYING)
		_app_signature_request (app_hash);

	return (state == SIGNATURE_SIGNED);
}

BOOLEAN _app_isappvalidbinary (
	_In_opt_ PR_STRING path
)
{
	if (!path)
		return FALSE;

	if (!_app_isappvalidpath (path))
		return FALSE;

	return _r_str_isendsswith2 (&path->sr, L".exe", TRUE);
}

BOOLEAN _app_isappvalidpath (
	_In_opt_ PR_STRING path
)
{
	if (_r_obj_isstringempty (path))
		return FALSE;

	if (path->length <= (4 * sizeof (WCHAR)))
		return FALSE;

	if (path->buffer[1] != L':' || path->buffer[2] != L'\\')
		return FALSE;

	return TRUE;
}

_Ret_maybenull_
PR_STRING _app_getappdisplayname (
	_In_ PITEM_APP ptr_app,
	_In_ BOOLEAN is_shortened
)
{
	if (ptr_app->app_hash == config.ntoskrnl_hash)
	{
		if (!_r_obj_isstringempty (ptr_app->original_path))
			return _r_obj_reference (ptr_app->original_path);
	}

	switch (ptr_app->type)
	{
		case DATA_APP_SERVICE:
		{
			if (!_r_obj_isstringempty (ptr_app->original_path))
				return _r_obj_reference (ptr_app->original_path);

			break;
		}

		case DATA_APP_UWP:
		{
			if (!_r_obj_isstringempty (ptr_app->display_name))
				return _r_obj_reference (ptr_app->display_name);

			if (!_r_obj_isstringempty (ptr_app->real_path))
				return _r_obj_reference (ptr_app->real_path);

			if (!_r_obj_isstringempty (ptr_app->original_path))
				return _r_obj_reference (ptr_app->original_path);

			break;
		}

		default:
		{
			break;
		}
	}

	if ((is_shortened || _r_config_getboolean_ex(L"ShowFilenames", TRUE, NULL)) && !_r_obj_isstringempty (ptr_app->short_name))
		return _r_obj_reference (ptr_app->short_name);

	if (!_r_obj_isstringempty (ptr_app->real_path))
		return _r_obj_reference (ptr_app->real_path);

	return NULL;
}

_Ret_maybenull_
PR_STRING _app_getapppath (
	_In_ PITEM_APP ptr_app
)
{
	PR_STRING path = NULL, string;

	if (ptr_app->type == DATA_APP_SERVICE || ptr_app->type == DATA_APP_UWP)
	{
		if (ptr_app->real_path)
			_r_obj_movereference ((PVOID_PTR)&path, _r_obj_reference (ptr_app->real_path));

		if (ptr_app->display_name)
			_r_obj_movereference ((PVOID_PTR)&path, _r_obj_reference (ptr_app->display_name));
	}

	if (ptr_app->original_path)
		_r_obj_movereference ((PVOID_PTR)&path, _r_obj_reference (ptr_app->original_path));

	if (ptr_app->real_path)
		_r_obj_movereference ((PVOID_PTR)&path, _r_obj_reference (ptr_app->real_path));

	if (path && _r_config_getboolean_ex(L"IsShortPath", TRUE, NULL))
	{
		string = _r_str_environmentunexpandstring (&path->sr);

		_r_obj_movereference ((PVOID_PTR)&path, _r_path_compact (&string->sr, 0x40));

		_r_obj_dereference (string);
	}

	return path;
}

VOID _app_getfileicon (
	_Inout_ PITEM_APP_INFO ptr_app_info
)
{
	LONG icon_id = 0;

	if (_r_config_getboolean_ex(L"IsIconsHidden", FALSE, NULL) || !_app_isappvalidbinary (ptr_app_info->path))
	{
		_app_icons_loadfromfile (NULL, ptr_app_info->type, &icon_id, NULL, TRUE);
	}
	else
	{
		_app_icons_loadfromfile (ptr_app_info->path, ptr_app_info->type, &icon_id, NULL, TRUE);
	}

	ptr_app_info->icon_id = icon_id;
}

_Success_ (return)
BOOLEAN _app_calculatefilehash (
	_In_ HANDLE hfile,
	_In_opt_ LPCWSTR algorithm_id,
	_Out_ PVOID_PTR out_file_hash,
	_Out_ PULONG out_file_hash_length,
	_Out_ HCATADMIN_PTR out_hcat_admin
)
{
	static R_INITONCE init_once = PR_INITONCE_INIT;
	static BOOL (WINAPI * _CryptCATAdminCalcHashFromFileHandle2)(HCATADMIN, HANDLE, DWORD*, BYTE*, DWORD) = NULL;
	static BOOL (WINAPI * _CryptCATAdminAcquireContext2)(HCATADMIN*, const GUID*, PCWSTR, const void*, DWORD) = NULL;

	GUID DriverActionVerify = DRIVER_ACTION_VERIFY;
	HCATADMIN hcat_admin;
	HINSTANCE hwintrust;
	PBYTE file_hash;
	ULONG file_hash_length = 0x20;
	NTSTATUS status;

	if (_r_initonce_begin (&init_once))
	{
		status = _r_sys_loadlibrary2 (L"wintrust.dll", 0, &hwintrust);

		if (NT_SUCCESS (status))
		{
			_CryptCATAdminCalcHashFromFileHandle2 = (BOOL (WINAPI *)(HCATADMIN, HANDLE, DWORD*, BYTE*, DWORD))_r_sys_getprocaddress (hwintrust, "CryptCATAdminCalcHashFromFileHandle2", 0);
			_CryptCATAdminAcquireContext2 = (BOOL (WINAPI *)(HCATADMIN*, const GUID*, PCWSTR, const void*, DWORD))_r_sys_getprocaddress (hwintrust, "CryptCATAdminAcquireContext2", 0);

			//_r_sys_freelibrary (hwintrust);
		}

		_r_initonce_end (&init_once);
	}

	// init as null
	*out_file_hash_length = 0;
	*out_hcat_admin = NULL;
	*out_file_hash = NULL;

	if (_CryptCATAdminAcquireContext2 && !_CryptCATAdminAcquireContext2 (&hcat_admin, &DriverActionVerify, algorithm_id, NULL, 0))
	{
		return FALSE;
	}
	else
	{
		if (!CryptCATAdminAcquireContext (&hcat_admin, &DriverActionVerify, 0))
			return FALSE;
	}

	file_hash = (PBYTE)_r_mem_allocate (file_hash_length);

	if (_CryptCATAdminCalcHashFromFileHandle2 && !_CryptCATAdminCalcHashFromFileHandle2 (hcat_admin, hfile, &file_hash_length, file_hash, 0))
	{
		file_hash = (PBYTE)_r_mem_reallocate (file_hash, file_hash_length);

		if (!_CryptCATAdminCalcHashFromFileHandle2 (hcat_admin, hfile, &file_hash_length, file_hash, 0))
		{
			CryptCATAdminReleaseContext (hcat_admin, 0);

			_r_mem_free (file_hash);

			return FALSE;
		}
	}
	else
	{
		if (!CryptCATAdminCalcHashFromFileHandle (hfile, &file_hash_length, file_hash, 0))
		{
			file_hash = (PBYTE)_r_mem_reallocate (file_hash, file_hash_length);

			if (!CryptCATAdminCalcHashFromFileHandle (hfile, &file_hash_length, file_hash, 0))
			{
				CryptCATAdminReleaseContext (hcat_admin, 0);

				_r_mem_free (file_hash);

				return FALSE;
			}
		}
	}

	*out_file_hash_length = file_hash_length;
	*out_hcat_admin = hcat_admin;
	*out_file_hash = file_hash;

	return TRUE;
}

_Ret_maybenull_
PR_STRING _app_verifygetstring (
	_In_ HANDLE state_data
)
{
	PCRYPT_PROVIDER_SGNR prov_signer;
	PCRYPT_PROVIDER_DATA prov_data;
	PCRYPT_PROVIDER_CERT prov_cert;
	PR_STRING string;
	ULONG idx = 0;
	DWORD name_type, count;
	PVOID name_para;
	ULONG length;

	prov_data = WTHelperProvDataFromStateData (state_data);

	if (prov_data)
	{
		while (TRUE)
		{
			prov_signer = WTHelperGetProvSignerFromChain (prov_data, idx, FALSE, 0);

			if (!prov_signer)
				break;

			prov_cert = WTHelperGetProvCertFromChain (prov_signer, idx);

			if (!prov_cert)
				break;

			name_type = CERT_NAME_ATTR_TYPE;
			name_para = (PVOID)szOID_COMMON_NAME;

			count = CertGetNameStringW (prov_cert->pCert, name_type, 0, name_para, NULL, 0);

			// fall back to any other display name when the common name is missing
			if (count <= 2)
			{
				name_type = CERT_NAME_SIMPLE_DISPLAY_TYPE;
				name_para = NULL;

				count = CertGetNameStringW (prov_cert->pCert, name_type, 0, name_para, NULL, 0);
			}

			if (count > 2)
			{
				length = count - 1;

				string = _r_obj_createstring_ex (NULL, length * sizeof (WCHAR));

				CertGetNameStringW (prov_cert->pCert, name_type, 0, name_para, string->buffer, length + 1);

				_r_str_trimtonullterminator (&string->sr);

				return string;
			}

			idx += 1;
		}
	}

	return NULL;
}

LONG _app_verifyfromfile (
	_In_ ULONG union_choice,
	_In_ PVOID union_data,
	_In_ LPGUID action_id,
	_In_opt_ PVOID policy_callback,
	_Out_ PR_STRING_PTR signature_string
)
{
	WINTRUST_DATA trust_data = {0};
	LONG status;

	trust_data.cbStruct = sizeof (WINTRUST_DATA);
	trust_data.dwUIChoice = WTD_UI_NONE;
	trust_data.fdwRevocationChecks = WTD_REVOKE_WHOLECHAIN;
	trust_data.pPolicyCallbackData = policy_callback;
	trust_data.dwUnionChoice = union_choice;
	trust_data.dwStateAction = WTD_STATEACTION_VERIFY;
	trust_data.dwProvFlags = WTD_SAFER_FLAG | WTD_DISABLE_MD2_MD4;

	if (union_choice == WTD_CHOICE_FILE)
	{
		trust_data.pFile = (PWINTRUST_FILE_INFO)union_data;
	}
	else if (union_choice == WTD_CHOICE_CATALOG)
	{
		trust_data.pCatalog = (PWINTRUST_CATALOG_INFO)union_data;
	}
	else
	{
		*signature_string = NULL;

		return STATUS_INVALID_PARAMETER;
	}

	if (_r_config_getboolean_ex(L"IsOCSPEnabled", FALSE, NULL))
	{
		trust_data.fdwRevocationChecks = WTD_REVOKE_WHOLECHAIN;
		trust_data.dwProvFlags = WTD_SAFER_FLAG;
	}
	else
	{
		trust_data.fdwRevocationChecks = WTD_REVOKE_NONE;
		trust_data.dwProvFlags = WTD_SAFER_FLAG | WTD_CACHE_ONLY_URL_RETRIEVAL;
	}

	trust_data.dwStateAction = WTD_STATEACTION_VERIFY;
	status = WinVerifyTrust (INVALID_HANDLE_VALUE, action_id, &trust_data);

	*signature_string = (status == ERROR_SUCCESS && trust_data.hWVTStateData) ? _app_verifygetstring (trust_data.hWVTStateData) : NULL;

	// close state data
	trust_data.dwStateAction = WTD_STATEACTION_CLOSE;
	WinVerifyTrust (INVALID_HANDLE_VALUE, action_id, &trust_data);

	return status;
}

NTSTATUS _app_verifyfilefromcatalog (
	_In_ HANDLE hfile,
	_In_ LPCWSTR path,
	_In_opt_ LPCWSTR algorithm_id,
	_Out_ PR_STRING_PTR signature_string
)
{
	GUID DriverActionVerify = DRIVER_ACTION_VERIFY;
	WINTRUST_CATALOG_INFO catalog_info = {0};
	DRIVER_VER_INFO ver_info = {0};
	CATALOG_INFO ci = {0};
	PR_STRING file_hash_tag, string = NULL;
	HCATADMIN hcat_admin;
	HCATINFO hcat_info;
	PVOID file_hash;
	LONG64 file_size;
	ULONG file_hash_length;
	NTSTATUS status;

	status = _r_fs_getsize (NULL, hfile, (PLARGE_INTEGER)&file_size);

	if (!NT_SUCCESS (status))
	{
		*signature_string = NULL;

		return status;
	}

	if (!file_size || file_size > _r_calc_megabytes2bytes64 (32))
	{
		*signature_string = NULL;

		return STATUS_FILE_TOO_LARGE;
	}

	status = TRUST_E_NOSIGNATURE;

	if (_app_calculatefilehash (hfile, algorithm_id, &file_hash, &file_hash_length, &hcat_admin))
	{
		hcat_info = CryptCATAdminEnumCatalogFromHash (hcat_admin, (PBYTE)file_hash, file_hash_length, 0, NULL);

		if (hcat_info)
		{
			file_hash_tag = _r_str_fromhex ((PUCHAR)file_hash, file_hash_length, TRUE);

			if (CryptCATCatalogInfoFromContext (hcat_info, &ci, 0))
			{
				// disable OS version checking by passing in a DRIVER_VER_INFO structure
				ver_info.cbStruct = sizeof (DRIVER_VER_INFO);

				catalog_info.cbStruct = sizeof (WINTRUST_CATALOG_INFO);
				catalog_info.pcwszCatalogFilePath = ci.wszCatalogFile;
				catalog_info.pcwszMemberFilePath = path;
				catalog_info.hMemberFile = hfile;
				catalog_info.pcwszMemberTag = file_hash_tag->buffer;
				catalog_info.pbCalculatedFileHash = (PBYTE)file_hash;
				catalog_info.cbCalculatedFileHash = file_hash_length;
				catalog_info.hCatAdmin = hcat_admin;

				status = _app_verifyfromfile (WTD_CHOICE_CATALOG, &catalog_info, &DriverActionVerify, &ver_info, &string);

				if (ver_info.pcSignerCertContext)
					CertFreeCertificateContext (ver_info.pcSignerCertContext);
			}

			CryptCATAdminReleaseCatalogContext (hcat_admin, hcat_info, 0);

			_r_obj_dereference (file_hash_tag);
		}

		*signature_string = string;

		CryptCATAdminReleaseContext (hcat_admin, 0);

		_r_mem_free (file_hash);
	}
	else
	{
		*signature_string = NULL;

		return TRUST_E_SUBJECT_FORM_UNKNOWN;
	}

	return status;
}

#define SIGNATURE_CACHE_TTL 5
#define SIGNATURE_RETRY_TIMEOUT 5
#define SIGNATURE_WAIT_TIMEOUT 2000
#define SIGNATURE_STUCK_TIMEOUT 60000 // verification stuck longer than this is treated as hung

typedef struct _SIGNATURE_WORK
{
	PITEM_APP_INFO ptr_app_info;

	ULONG app_hash;
	ULONG generation;

	BOOLEAN is_refresh;
} SIGNATURE_WORK, *PSIGNATURE_WORK;

static BOOLEAN _app_signature_query (
	_In_ PITEM_APP_INFO ptr_app_info,
	_In_ HANDLE hfile,
	_Out_ PR_STRING_PTR out_signature,
	_Out_ PBOOLEAN out_is_unsigned
)
{
	GUID WinTrustActionGenericVerifyV2 = WINTRUST_ACTION_GENERIC_VERIFY_V2;
	WINTRUST_FILE_INFO file_info = {0};
	PR_STRING string = NULL;
	LONG status;

	*out_signature = NULL;
	*out_is_unsigned = FALSE;

	file_info.cbStruct = sizeof (WINTRUST_FILE_INFO);
	file_info.pcwszFilePath = ptr_app_info->path->buffer;
	file_info.hFile = hfile;

	status = _app_verifyfromfile (WTD_CHOICE_FILE, &file_info, &WinTrustActionGenericVerifyV2, NULL, &string);

	if (status == TRUST_E_NOSIGNATURE)
	{
		status = _app_verifyfilefromcatalog (hfile, ptr_app_info->path->buffer, _r_sys_isosversiongreaterorequal (WINDOWS_8) ? BCRYPT_SHA256_ALGORITHM : NULL, &string);

		if (status == TRUST_E_NOSIGNATURE)
			status = _app_verifyfilefromcatalog (hfile, ptr_app_info->path->buffer, BCRYPT_SHA1_ALGORITHM, &string);
	}

	*out_signature = string;

	if (string)
		return TRUE;

	if (status == ERROR_SUCCESS)
	{
		// the signature was verified, only the display name is missing
		return TRUE;
	}

	if (status == TRUST_E_NOSIGNATURE || status == STATUS_FILE_TOO_LARGE || NT_SUCCESS (status))
	{
		// no signature found (or the catalog path is skipped above the size limit
		// and the embedded check also returned no signature)
		*out_is_unsigned = TRUE;

		return TRUE;
	}

	return FALSE;
}

static PITEM_APP_INFO _app_signature_get_appinfo (
	_In_ ULONG app_hash
)
{
	PITEM_APP_INFO ptr_app_info;
	PITEM_APP ptr_app;

	ptr_app_info = _app_getappinfobyhash2 (app_hash);

	if (ptr_app_info)
		return ptr_app_info;

	ptr_app = _app_getappitem (app_hash);

	if (ptr_app)
	{
		if (_app_isappvalidbinary (ptr_app->real_path))
			_app_getfileinformation (ptr_app->real_path, ptr_app->app_hash, ptr_app->type, _app_listview_getbytype (ptr_app->type));

		_r_obj_dereference (ptr_app);
	}

	return _app_getappinfobyhash2 (app_hash);
}

static VOID _app_signature_notify_ui (
	_In_ PITEM_APP_INFO ptr_app_info
)
{
	HWND hwnd;

	hwnd = _r_app_gethwnd ();

	if (hwnd && ptr_app_info->listview_id)
		PostMessageW (hwnd, WM_UPDATEAPPITEM, (WPARAM)ptr_app_info->app_hash, (LPARAM)ptr_app_info->listview_id);
}

static VOID _app_signature_set_error (
	_Inout_ PITEM_APP_INFO ptr_app_info,
	_In_ ULONG generation,
	_In_ LONG64 now
)
{
	_r_queuedlock_acquireexclusive (&lock_cache_information);

	if (ptr_app_info->signature_state == SIGNATURE_VERIFYING)
	{
		if (ptr_app_info->signature_generation != generation)
		{
			// an invalidate/reset happened while this verification was running;
			// release the state so a new request can start instead of hanging
			ptr_app_info->signature_state = SIGNATURE_UNKNOWN;
			ptr_app_info->is_signature_queued = 0;
		}
		else
		{
			ptr_app_info->signature_state = SIGNATURE_ERROR;
			ptr_app_info->signature_retry_time = now + SIGNATURE_RETRY_TIMEOUT;
			ptr_app_info->signature_checked_time = 0;
			ptr_app_info->has_signature_identity = FALSE;

			if (ptr_app_info->signature_info)
				_r_obj_clearreference ((PVOID_PTR)&ptr_app_info->signature_info);
		}

		if (ptr_app_info->hsignature_event)
			SetEvent (ptr_app_info->hsignature_event);
	}

	_r_queuedlock_releaseexclusive (&lock_cache_information);
}

// watchdog: if a verification worker hangs, the state would stay VERIFYING forever
// and every later request would just "wait" on a dead verifier. promote the stuck
// state to a retryable error instead.
// caller must hold lock_cache_information (exclusive)
static BOOLEAN _app_signature_break_stuck_locked (
	_Inout_ PITEM_APP_INFO ptr_app_info
)
{
	LONG64 now;

	if (ptr_app_info->signature_state != SIGNATURE_VERIFYING ||
		(GetTickCount64 () - ptr_app_info->signature_verify_tick) <= SIGNATURE_STUCK_TIMEOUT)
	{
		return FALSE;
	}

	now = _r_unixtime_now ();

	// bump the generation so a late worker cannot overwrite the reset state
	ptr_app_info->signature_generation += 1;
	ptr_app_info->signature_state = SIGNATURE_ERROR;
	ptr_app_info->signature_retry_time = now + SIGNATURE_RETRY_TIMEOUT;
	ptr_app_info->signature_checked_time = 0;
	ptr_app_info->has_signature_identity = FALSE;
	ptr_app_info->is_signature_queued = 0;

	if (ptr_app_info->signature_info)
		_r_obj_clearreference ((PVOID_PTR)&ptr_app_info->signature_info);

	if (ptr_app_info->hsignature_event)
		SetEvent (ptr_app_info->hsignature_event);

	return TRUE;
}

static VOID _app_signature_break_stuck (
	_Inout_ PITEM_APP_INFO ptr_app_info
)
{
	BOOLEAN is_changed;

	_r_queuedlock_acquireexclusive (&lock_cache_information);

	is_changed = _app_signature_break_stuck_locked (ptr_app_info);

	_r_queuedlock_releaseexclusive (&lock_cache_information);

	if (is_changed)
		_app_signature_notify_ui (ptr_app_info);
}

static BOOLEAN _app_signature_verify_ex (
	_In_ PITEM_APP_INFO ptr_app_info,
	_In_ BOOLEAN is_worker,
	_In_ ULONG expected_generation,
	_Out_opt_ PR_STRING_PTR out_signature
)
{
	HANDLE hfile;
	HANDLE hwait;
	FILE_IDENTITY identity;
	PR_STRING result;
	LONG64 now;
	ULONGLONG start_tick;
	ULONG generation;
	BOOLEAN is_identity_ready;
	BOOLEAN is_stale_probe;
	BOOLEAN is_unsigned;
	BOOLEAN is_known;
	NTSTATUS status;

	if (out_signature)
		*out_signature = NULL;

	if (!_r_config_getboolean_ex(L"IsCertificatesEnabled", TRUE, NULL))
		return FALSE;

	start_tick = GetTickCount64 ();

	while (TRUE)
	{
		if (!_r_config_getboolean_ex(L"IsCertificatesEnabled", TRUE, NULL))
			return FALSE;

		now = _r_unixtime_now ();
		hfile = NULL;
		is_identity_ready = FALSE;
		is_stale_probe = FALSE;

		_r_queuedlock_acquireexclusive (&lock_cache_information);

		if (is_worker)
		{
			if (ptr_app_info->signature_generation != expected_generation ||
				ptr_app_info->signature_state != SIGNATURE_QUEUED)
			{
				_r_queuedlock_releaseexclusive (&lock_cache_information);

				return FALSE;
			}
		}

		if (ptr_app_info->signature_state == SIGNATURE_VERIFYING)
		{
			if (!ptr_app_info->hsignature_event)
				ptr_app_info->hsignature_event = CreateEventW (NULL, TRUE, FALSE, NULL);

			hwait = ptr_app_info->hsignature_event;

			_r_queuedlock_releaseexclusive (&lock_cache_information);

			{
				ULONGLONG elapsed = GetTickCount64 () - start_tick;

				if (elapsed >= (SIGNATURE_WAIT_TIMEOUT + 500))
				{
					// give up waiting, but first unstick a verifier that hung for good
					_app_signature_break_stuck (ptr_app_info);

					return FALSE;
				}

				if (hwait)
				{
					if (WaitForSingleObject (hwait, (DWORD)((SIGNATURE_WAIT_TIMEOUT + 500) - elapsed)) != WAIT_OBJECT_0)
					{
						_app_signature_break_stuck (ptr_app_info);

						return FALSE;
					}
				}
				else
				{
					_r_sys_sleep (25);
				}
			}

			continue;
		}

		if ((ptr_app_info->signature_state == SIGNATURE_SIGNED || ptr_app_info->signature_state == SIGNATURE_UNSIGNED) &&
			(ptr_app_info->signature_checked_time != 0) &&
			(now - ptr_app_info->signature_checked_time) <= SIGNATURE_CACHE_TTL)
		{
			if (out_signature && ptr_app_info->signature_state == SIGNATURE_SIGNED && ptr_app_info->signature_info)
				*out_signature = _r_obj_reference (ptr_app_info->signature_info);

			_r_queuedlock_releaseexclusive (&lock_cache_information);

			return TRUE;
		}

		if (ptr_app_info->signature_state == SIGNATURE_ERROR &&
			ptr_app_info->signature_retry_time > now)
		{
			_r_queuedlock_releaseexclusive (&lock_cache_information);

			return FALSE;
		}

		if (ptr_app_info->signature_state == SIGNATURE_UNKNOWN ||
			ptr_app_info->signature_state == SIGNATURE_ERROR ||
			ptr_app_info->signature_state == SIGNATURE_QUEUED)
		{
			ptr_app_info->signature_state = SIGNATURE_VERIFYING;
			ptr_app_info->is_signature_queued = 0;
			ptr_app_info->signature_checked_time = 0;
			ptr_app_info->has_signature_identity = FALSE;
			ptr_app_info->signature_verify_tick = GetTickCount64 ();

			if (ptr_app_info->signature_info)
				_r_obj_clearreference ((PVOID_PTR)&ptr_app_info->signature_info);

			if (!ptr_app_info->hsignature_event)
				ptr_app_info->hsignature_event = CreateEventW (NULL, TRUE, FALSE, NULL);
			else
				ResetEvent (ptr_app_info->hsignature_event);

			generation = ptr_app_info->signature_generation;

			_r_queuedlock_releaseexclusive (&lock_cache_information);
		}
		else
		{
			// terminal state with expired cache: probe identity before re-verifying
			is_stale_probe = TRUE;
			generation = ptr_app_info->signature_generation;

			_r_queuedlock_releaseexclusive (&lock_cache_information);
		}

		status = _r_fs_openfile (
			&ptr_app_info->path->sr,
			GENERIC_READ,
			FILE_SHARE_READ | FILE_SHARE_DELETE | FILE_SHARE_WRITE,
			0,
			FALSE,
			&hfile
		);

		if (NT_SUCCESS (status))
			is_identity_ready = _app_get_file_identity (hfile, &identity);

		if (!NT_SUCCESS (status) || !is_identity_ready)
		{
			if (hfile)
				NtClose (hfile);

			if (is_stale_probe)
			{
				_r_queuedlock_acquireexclusive (&lock_cache_information);

				if (ptr_app_info->signature_generation == generation &&
					(ptr_app_info->signature_state == SIGNATURE_SIGNED || ptr_app_info->signature_state == SIGNATURE_UNSIGNED))
				{
					ptr_app_info->signature_state = SIGNATURE_ERROR;
					ptr_app_info->signature_retry_time = now + SIGNATURE_RETRY_TIMEOUT;
					ptr_app_info->signature_checked_time = 0;
					ptr_app_info->has_signature_identity = FALSE;

					if (ptr_app_info->signature_info)
						_r_obj_clearreference ((PVOID_PTR)&ptr_app_info->signature_info);

					if (ptr_app_info->hsignature_event)
						SetEvent (ptr_app_info->hsignature_event);
				}

				_r_queuedlock_releaseexclusive (&lock_cache_information);

				_app_signature_notify_ui (ptr_app_info);

			}
			else
			{
				_app_signature_set_error (ptr_app_info, generation, now);
				_app_signature_notify_ui (ptr_app_info);
			}

			return FALSE;
		}

		if (is_stale_probe)
		{
			_r_queuedlock_acquireexclusive (&lock_cache_information);

			if (ptr_app_info->signature_state == SIGNATURE_VERIFYING)
			{
				_r_queuedlock_releaseexclusive (&lock_cache_information);

				NtClose (hfile);

				continue;
			}

			if (ptr_app_info->signature_generation != generation)
			{
				_r_queuedlock_releaseexclusive (&lock_cache_information);

				NtClose (hfile);

				continue;
			}

			if ((ptr_app_info->signature_state == SIGNATURE_SIGNED || ptr_app_info->signature_state == SIGNATURE_UNSIGNED) &&
				ptr_app_info->has_signature_identity &&
				_app_file_identity_equal (&identity, &ptr_app_info->signature_identity))
			{
				ptr_app_info->signature_checked_time = now;

				if (out_signature && ptr_app_info->signature_state == SIGNATURE_SIGNED && ptr_app_info->signature_info)
					*out_signature = _r_obj_reference (ptr_app_info->signature_info);

				_r_queuedlock_releaseexclusive (&lock_cache_information);

				NtClose (hfile);

				return TRUE;
			}

			ptr_app_info->signature_state = SIGNATURE_VERIFYING;
			ptr_app_info->is_signature_queued = 0;
			ptr_app_info->signature_checked_time = 0;
			ptr_app_info->has_signature_identity = FALSE;
			ptr_app_info->signature_verify_tick = GetTickCount64 ();

			if (ptr_app_info->signature_info)
				_r_obj_clearreference ((PVOID_PTR)&ptr_app_info->signature_info);

			if (!ptr_app_info->hsignature_event)
				ptr_app_info->hsignature_event = CreateEventW (NULL, TRUE, FALSE, NULL);
			else
				ResetEvent (ptr_app_info->hsignature_event);

			generation = ptr_app_info->signature_generation;

			_r_queuedlock_releaseexclusive (&lock_cache_information);
		}

		is_known = _app_signature_query (ptr_app_info, hfile, &result, &is_unsigned);

		{
			FILE_IDENTITY identity_after;

			// the file must not change while we verify it
			if (!_app_get_file_identity (hfile, &identity_after) ||
				!_app_file_identity_equal (&identity, &identity_after))
			{
				if (result)
					_r_obj_dereference (result);

				NtClose (hfile);

				_app_signature_set_error (ptr_app_info, generation, _r_unixtime_now ());
				_app_signature_notify_ui (ptr_app_info);

				return FALSE;
			}
		}

		now = _r_unixtime_now ();

		_r_queuedlock_acquireexclusive (&lock_cache_information);

		if (ptr_app_info->signature_generation != generation)
		{
			if (ptr_app_info->signature_state == SIGNATURE_VERIFYING)
				ptr_app_info->signature_state = SIGNATURE_UNKNOWN;

			ptr_app_info->is_signature_queued = 0;

			if (ptr_app_info->hsignature_event)
				SetEvent (ptr_app_info->hsignature_event);

			_r_queuedlock_releaseexclusive (&lock_cache_information);

			if (result)
				_r_obj_dereference (result);

			NtClose (hfile);

			if ((GetTickCount64 () - start_tick) >= (SIGNATURE_WAIT_TIMEOUT + 500))
				return FALSE;

			continue;
		}

		if (result)
			ptr_app_info->signature_state = SIGNATURE_SIGNED;
		else if (!is_known)
			ptr_app_info->signature_state = SIGNATURE_ERROR;
		else
			ptr_app_info->signature_state = is_unsigned ? SIGNATURE_UNSIGNED : SIGNATURE_SIGNED; // verified with no display name

		ptr_app_info->signature_identity = identity;
		ptr_app_info->has_signature_identity = TRUE;
		ptr_app_info->signature_checked_time = now;
		ptr_app_info->signature_retry_time = is_known ? 0 : (now + SIGNATURE_RETRY_TIMEOUT);

		_r_obj_movereference ((PVOID_PTR)&ptr_app_info->signature_info, result);

		if (out_signature && ptr_app_info->signature_state == SIGNATURE_SIGNED && ptr_app_info->signature_info)
			*out_signature = _r_obj_reference (ptr_app_info->signature_info);

		if (ptr_app_info->hsignature_event)
			SetEvent (ptr_app_info->hsignature_event);

		_r_queuedlock_releaseexclusive (&lock_cache_information);

		NtClose (hfile);

		_app_signature_notify_ui (ptr_app_info);

		return is_known;
	}
}

VOID NTAPI _app_queue_signatureinfo (
	_In_ PVOID arglist
)
{
	PSIGNATURE_WORK work = (PSIGNATURE_WORK)arglist;
	PITEM_APP_INFO ptr_app_info;

	if (!work)
		return;

	ptr_app_info = work->ptr_app_info;

	_r_queuedlock_acquireexclusive (&lock_cache_information);

	if (ptr_app_info->signature_generation != work->generation)
	{
		// superseded by invalidation or a new generation
		_r_queuedlock_releaseexclusive (&lock_cache_information);

		_app_signature_request (work->app_hash);

		_r_obj_dereference (ptr_app_info);

		_r_mem_free (work);

		return;
	}

	_r_queuedlock_releaseexclusive (&lock_cache_information);

	if (work->is_refresh)
		_app_signature_verify_ex (ptr_app_info, FALSE, 0, NULL);
	else
		_app_signature_verify_ex (ptr_app_info, TRUE, work->generation, NULL);

	_r_queuedlock_acquireexclusive (&lock_cache_information);

	if (ptr_app_info->signature_generation == work->generation)
	{
		ptr_app_info->is_signature_queued = 0;

		if (ptr_app_info->signature_state == SIGNATURE_QUEUED)
			ptr_app_info->signature_state = SIGNATURE_UNKNOWN;
	}

	_r_queuedlock_releaseexclusive (&lock_cache_information);

	_app_signature_request (work->app_hash);

	_r_obj_dereference (ptr_app_info);

	_r_mem_free (work);
}

ENUM_SIGNATURE_STATE _app_getsignaturestate (
	_In_ ULONG app_hash
)
{
	PITEM_APP_INFO ptr_app_info;
	ENUM_SIGNATURE_STATE state = SIGNATURE_UNKNOWN;

	if (!_r_config_getboolean_ex(L"IsCertificatesEnabled", TRUE, NULL))
		return SIGNATURE_UNKNOWN;

	ptr_app_info = _app_getappinfobyhash2 (app_hash);

	if (!ptr_app_info)
		return SIGNATURE_UNKNOWN;

	_r_queuedlock_acquireshared (&lock_cache_information);

	state = ptr_app_info->signature_state;

	_r_queuedlock_releaseshared (&lock_cache_information);

	_r_obj_dereference (ptr_app_info);

	return state;
}

BOOLEAN _app_signature_request (
	_In_ ULONG app_hash
)
{
	PITEM_APP_INFO ptr_app_info;
	PSIGNATURE_WORK work;
	ENUM_SIGNATURE_STATE state;
	LONG64 now;
	BOOLEAN is_needed = FALSE;
	BOOLEAN is_refresh = FALSE;

	if (!_r_config_getboolean_ex(L"IsCertificatesEnabled", TRUE, NULL))
		return FALSE;

	ptr_app_info = _app_signature_get_appinfo (app_hash);

	if (!ptr_app_info)
		return FALSE;

	now = _r_unixtime_now ();

	_r_queuedlock_acquireexclusive (&lock_cache_information);

	state = ptr_app_info->signature_state;

	if (state == SIGNATURE_VERIFYING)
	{
		// a hung verifier must not block requests forever; the watchdog resets
		// the state to a retryable error (and bumps the generation)
		if (_app_signature_break_stuck_locked (ptr_app_info))
		{
			state = ptr_app_info->signature_state;

			_app_signature_notify_ui (ptr_app_info);
		}
	}

	if (state == SIGNATURE_QUEUED || state == SIGNATURE_VERIFYING)
	{
		_r_queuedlock_releaseexclusive (&lock_cache_information);

		_r_obj_dereference (ptr_app_info);

		return TRUE;
	}

	if (ptr_app_info->is_signature_queued)
	{
		_r_queuedlock_releaseexclusive (&lock_cache_information);

		_r_obj_dereference (ptr_app_info);

		return TRUE;
	}

	if (state == SIGNATURE_UNKNOWN)
	{
		is_needed = TRUE;
	}
	else if (state == SIGNATURE_ERROR)
	{
		is_needed = (ptr_app_info->signature_retry_time <= now);
	}
	else // SIGNATURE_SIGNED / SIGNATURE_UNSIGNED
	{
		if (ptr_app_info->signature_checked_time == 0 ||
			(now - ptr_app_info->signature_checked_time) > SIGNATURE_CACHE_TTL)
		{
			is_needed = TRUE;
			is_refresh = TRUE;
		}
	}

	if (is_needed)
	{
		work = (PSIGNATURE_WORK)_r_mem_allocate (sizeof (SIGNATURE_WORK));

		if (work)
		{
			ptr_app_info->is_signature_queued = 1;

			if (!is_refresh)
				ptr_app_info->signature_state = SIGNATURE_QUEUED;

			work->ptr_app_info = (PITEM_APP_INFO)_r_obj_reference (ptr_app_info);
			work->app_hash = app_hash;
			work->generation = ptr_app_info->signature_generation;
			work->is_refresh = is_refresh;

			_r_queuedlock_releaseexclusive (&lock_cache_information);

			_r_workqueue_queueitem (&signature_queue, &_app_queue_signatureinfo, work);

			_r_obj_dereference (ptr_app_info);

			return TRUE;
		}
	}

	_r_queuedlock_releaseexclusive (&lock_cache_information);

	_r_obj_dereference (ptr_app_info);

	return FALSE;
}

VOID _app_signature_invalidate (
	_In_ ULONG app_hash
)
{
	PITEM_APP_INFO ptr_app_info;

	ptr_app_info = _app_getappinfobyhash2 (app_hash);

	if (!ptr_app_info)
		return;

	_r_queuedlock_acquireexclusive (&lock_cache_information);

	ptr_app_info->signature_generation += 1;
	ptr_app_info->signature_checked_time = 0;
	ptr_app_info->signature_retry_time = 0;
	ptr_app_info->has_signature_identity = FALSE;
	ptr_app_info->is_signature_queued = 0;

	if (ptr_app_info->signature_info)
		_r_obj_clearreference ((PVOID_PTR)&ptr_app_info->signature_info);

	if (ptr_app_info->signature_state != SIGNATURE_VERIFYING)
		ptr_app_info->signature_state = SIGNATURE_UNKNOWN;

	_r_queuedlock_releaseexclusive (&lock_cache_information);

	_r_obj_dereference (ptr_app_info);
}

VOID _app_signature_reset_all (
	VOID
)
{
	PITEM_APP_INFO ptr_app_info = NULL;
	ULONG_PTR enum_key = 0;

	if (!cache_information)
		return;

	_r_queuedlock_acquireexclusive (&lock_cache_information);

	while (_r_obj_enumhashtablepointer (cache_information, (PVOID_PTR)&ptr_app_info, NULL, &enum_key))
	{
		if (!ptr_app_info)
			continue;

		ptr_app_info->signature_generation += 1;
		ptr_app_info->signature_checked_time = 0;
		ptr_app_info->signature_retry_time = 0;
		ptr_app_info->has_signature_identity = FALSE;
		ptr_app_info->is_signature_queued = 0;

		if (ptr_app_info->signature_info)
			_r_obj_clearreference ((PVOID_PTR)&ptr_app_info->signature_info);

		if (ptr_app_info->signature_state != SIGNATURE_VERIFYING)
			ptr_app_info->signature_state = SIGNATURE_UNKNOWN;
	}

	_r_queuedlock_releaseexclusive (&lock_cache_information);
}

BOOLEAN _app_signature_verify_sync (
	_In_ ULONG app_hash,
	_Out_opt_ PR_STRING_PTR out_signature
)
{
	PITEM_APP_INFO ptr_app_info;
	BOOLEAN is_known = FALSE;

	if (out_signature)
		*out_signature = NULL;

	ptr_app_info = _app_signature_get_appinfo (app_hash);

	if (!ptr_app_info)
		return FALSE;

	is_known = _app_signature_verify_ex (ptr_app_info, FALSE, 0, out_signature);

	_r_obj_dereference (ptr_app_info);

	return is_known;
}

VOID _app_getfileversioninfo (
	_Inout_ PITEM_APP_INFO ptr_app_info
)
{
	VS_FIXEDFILEINFO *ver_info = NULL;
	PR_STRING version_string = NULL;
	R_STORAGE ver_block = {0};
	R_STRINGBUILDER sb;
	HINSTANCE hlibrary;
	PR_STRING string;
	LCID lcid;
	NTSTATUS status;

	// clean value
	_r_queuedlock_acquireexclusive (&lock_cache_information);

	__try
	{
		if (ptr_app_info->version_info)
			_r_obj_clearreference ((PVOID_PTR)&ptr_app_info->version_info);
	}
	__except (EXCEPTION_EXECUTE_HANDLER)
	{
		NOTHING;
	}

	_r_queuedlock_releaseexclusive (&lock_cache_information);

	status = _r_sys_loadlibraryasresource (&ptr_app_info->path->sr, &hlibrary);

	if (!NT_SUCCESS (status))
		goto CleanupExit;

	status = _r_res_loadresource (hlibrary, RT_VERSION, MAKEINTRESOURCE (VS_VERSION_INFO), 0, &ver_block);

	if (!NT_SUCCESS (status))
		goto CleanupExit;

	_r_obj_initializestringbuilder (&sb, 0);

	lcid = _r_res_querytranslation (ver_block.buffer);

	// get file description
	string = _r_res_querystring (ver_block.buffer, L"FileDescription", lcid);

	if (string)
	{
		_r_obj_appendstringbuilder (&sb, SZ_TAB);
		_r_obj_appendstringbuilder2 (&sb, &string->sr);

		_r_obj_dereference (string);
	}

	// get file version
	if (_r_res_queryversion (ver_block.buffer, (PVOID_PTR)&ver_info))
	{
		_r_obj_appendstringbuilder (&sb, _r_obj_isstringempty2 (sb.string) ? SZ_TAB : L" ");
		_r_obj_appendstringbuilderformat (&sb, L"%d.%d", HIWORD (ver_info->dwFileVersionMS), LOWORD (ver_info->dwFileVersionMS));

		if (HIWORD (ver_info->dwFileVersionLS) || LOWORD (ver_info->dwFileVersionLS))
		{
			_r_obj_appendstringbuilderformat (&sb, L".%d", HIWORD (ver_info->dwFileVersionLS));

			if (LOWORD (ver_info->dwFileVersionLS))
				_r_obj_appendstringbuilderformat (&sb, L".%d", LOWORD (ver_info->dwFileVersionLS));
		}
	}

	if (!_r_obj_isstringempty2 (sb.string))
		_r_obj_appendstringbuilder (&sb, SZ_CRLF);

	// get file company
	string = _r_res_querystring (ver_block.buffer, L"CompanyName", lcid);

	if (string)
	{
		_r_obj_appendstringbuilder (&sb, SZ_TAB);
		_r_obj_appendstringbuilder2 (&sb, &string->sr);
		_r_obj_appendstringbuilder (&sb, SZ_CRLF);

		_r_obj_dereference (string);
	}

	version_string = _r_obj_finalstringbuilder (&sb);

	_r_str_trimstring2 (&version_string->sr, DIVIDER_TRIM, 0);

CleanupExit:

	_r_queuedlock_acquireexclusive (&lock_cache_information);

	_r_obj_movereference ((PVOID_PTR)&ptr_app_info->version_info, version_string);

	_r_queuedlock_releaseexclusive (&lock_cache_information);

	if (hlibrary)
		_r_sys_freelibrary (hlibrary);
}

_Ret_maybenull_
PR_STRING _app_getfilehashinfo (
	_In_ HANDLE hfile,
	_In_ ULONG app_hash
)
{
	PITEM_APP ptr_app;
	PR_STRING string = NULL;

	ptr_app = _app_getappitem (app_hash);

	if (!ptr_app)
		return NULL;

	_r_crypt_getfilehash (BCRYPT_SHA256_ALGORITHM, NULL, hfile, &string);

	_r_obj_movereference ((PVOID_PTR)&ptr_app->hash, string);

	return ptr_app->hash;
}

ULONG _app_addcolor (
	_In_ ULONG locale_id,
	_In_ LPCWSTR config_name,
	_In_ LPCWSTR config_value,
	_In_ COLORREF default_clr,
	_In_ BOOLEAN is_enabled
)
{
	ITEM_COLOR ptr_clr = {0};
	ULONG hash_code;

	ptr_clr.config_name = _r_obj_createstring (config_name);
	ptr_clr.config_value = _r_obj_createstring (config_value);
	ptr_clr.new_clr = _r_config_getulong_ex(config_value, default_clr, L"colors");

	ptr_clr.default_clr = default_clr;
	ptr_clr.locale_id = locale_id;
	ptr_clr.is_enabled = is_enabled;

	hash_code = _r_str_gethash2 (&ptr_clr.config_name->sr, TRUE);

	_r_obj_addhashtableitem (colors_table, hash_code, &ptr_clr);

	return hash_code;
}

_Success_ (return != 0)
COLORREF _app_getcolorvalue (
	_In_ ULONG color_hash
)
{
	PITEM_COLOR ptr_clr = (PITEM_COLOR)_r_obj_findhashtable (colors_table, color_hash);

	if (ptr_clr)
		return ptr_clr->new_clr ? ptr_clr->new_clr : ptr_clr->default_clr;

	return 0;
}

BOOLEAN _app_setruletoapp (
	_In_ HWND hwnd,
	_Inout_ PITEM_RULE ptr_rule,
	_In_ INT item_id,
	_In_ PITEM_APP ptr_app,
	_In_ BOOLEAN is_enable
)
{
	INT listview_id;

	if ((ptr_rule->is_fordriver || ptr_rule->is_forservice) && _app_issystemhash (ptr_app->app_hash))
		return FALSE;

	if (is_enable == (_r_obj_findhashtable (ptr_rule->apps, ptr_app->app_hash) != NULL))
		return FALSE;

	if (is_enable)
	{
		_r_obj_addhashtableitem (ptr_rule->apps, ptr_app->app_hash, NULL);

		_app_ruleenable (ptr_rule, TRUE, TRUE);
	}
	else
	{
		_r_obj_removehashtableitem (ptr_rule->apps, ptr_app->app_hash);

		if (_r_obj_isempty (ptr_rule->apps))
			_app_ruleenable (ptr_rule, FALSE, TRUE);
	}

	if (item_id != INT_ERROR)
	{
		listview_id = _app_listview_getbytype (ptr_rule->type);

		if (listview_id != 0)
			_app_listview_updateitemby_param (hwnd, _app_listview_getitemcontext (hwnd, listview_id, item_id), FALSE);
	}

	_app_listview_updateitemby_param (hwnd, ptr_app->app_hash, TRUE);

	return TRUE;
}

_Success_ (return)
BOOLEAN _app_parsenetworkstring (
	_In_ PCR_STRINGREF network_string,
	_Inout_ PITEM_ADDRESS address
)
{
	NET_ADDRESS_INFO ni, ni_end;
	WCHAR rule_string[0x100];
	ULONG mask, types;
	USHORT port = 0, range_port1 = 0, range_port2 = 0;
	BYTE prefix_length;
	ULONG status;

	types = NET_STRING_IP_ADDRESS | NET_STRING_IP_ADDRESS_NO_SCOPE | NET_STRING_IP_SERVICE | NET_STRING_IP_NETWORK;

	if (address->is_range)
	{
		status = ParseNetworkString (address->range_start, types, &ni, &range_port1, NULL);

		if (status != ERROR_SUCCESS)
		{
			_r_log (LOG_LEVEL_INFO, NULL, L"ParseNetworkString", address->range_start, status);

			return FALSE;
		}

		status = ParseNetworkString (address->range_end, types, &ni_end, &range_port2, NULL);

		if (status != ERROR_SUCCESS)
		{
			_r_log (LOG_LEVEL_INFO, NULL, L"ParseNetworkString", address->range_end, status);

			return FALSE;
		}

		if (range_port2)
		{
			port = range_port2;
		}
		else if (range_port1)
		{
			port = range_port1;
		}
		else
		{
			port = 0;
		}
	}
	else
	{
		_r_str_copystring (rule_string, RTL_NUMBER_OF (rule_string), (PR_STRINGREF)network_string);

		status = ParseNetworkString (rule_string, types, &ni, &port, &prefix_length);

		if (status != ERROR_SUCCESS)
		{
			_r_log (LOG_LEVEL_INFO, NULL, L"ParseNetworkString", rule_string, status);

			return FALSE;
		}
	}

	address->format = ni.Format;
	address->port = port;

	if (ni.Format == NET_ADDRESS_IPV4)
	{
		if (address->is_range)
		{
			address->range.valueLow.type = FWP_UINT32;
			address->range.valueLow.uint32 = _r_byteswap_ulong (ni.Ipv4Address.sin_addr.S_un.S_addr);

			address->range.valueHigh.type = FWP_UINT32;
			address->range.valueHigh.uint32 = _r_byteswap_ulong (ni_end.Ipv4Address.sin_addr.S_un.S_addr);
		}
		else
		{
			mask = 0;

			if (ConvertLengthToIpv4Mask (prefix_length, &mask) == NOERROR)
				mask = _r_byteswap_ulong (mask);

			address->addr4.addr = _r_byteswap_ulong (ni.Ipv4Address.sin_addr.S_un.S_addr);
			address->addr4.mask = mask;
		}

		return TRUE;
	}
	else if (ni.Format == NET_ADDRESS_IPV6)
	{
		if (address->is_range)
		{
			address->range.valueLow.type = FWP_BYTE_ARRAY16_TYPE;

			RtlCopyMemory (address->addr6_low, ni.Ipv6Address.sin6_addr.u.Byte, FWP_V6_ADDR_SIZE);
			address->range.valueLow.byteArray16 = (FWP_BYTE_ARRAY16*)address->addr6_low;

			address->range.valueHigh.type = FWP_BYTE_ARRAY16_TYPE;

			RtlCopyMemory (address->addr6_high, ni_end.Ipv6Address.sin6_addr.u.Byte, FWP_V6_ADDR_SIZE);
			address->range.valueHigh.byteArray16 = (FWP_BYTE_ARRAY16*)address->addr6_high;
		}
		else
		{
			RtlCopyMemory (address->addr6.addr, ni.Ipv6Address.sin6_addr.u.Byte, FWP_V6_ADDR_SIZE);
			address->addr6.prefixLength = min (prefix_length, 128);
		}

		return TRUE;
	}
	else
	{
		// unknown address family
	}

	return FALSE;
}

_Success_ (return)
BOOLEAN _app_preparserulestring (
	_In_ PCR_STRINGREF rule,
	_Out_ PITEM_ADDRESS address
)
{
	WCHAR valid_chars[] = {
		L'.',
		L':',
		L'[',
		L']',
		L'-',
		L'_',
		L'/',
	};

	R_STRINGREF range_start_part, range_end_part;
	WCHAR rule_string[0x100];
	ULONG_PTR length;
	ULONG types;
	BOOLEAN is_valid;
	ULONG status;

	length = _r_str_getlength2 ((PR_STRINGREF)rule);

	for (ULONG_PTR i = 0; i < length; i++)
	{
		if (IsCharAlphaNumericW (rule->buffer[i]))
			continue;

		is_valid = FALSE;

		for (ULONG_PTR j = 0; j < RTL_NUMBER_OF (valid_chars); j++)
		{
			if (rule->buffer[i] == valid_chars[j])
			{
				is_valid = TRUE;
				break;
			}
		}

		if (!is_valid)
			return FALSE;
	}

	// parse rule range
	address->is_range = _r_str_splitatchar ((PR_STRINGREF)rule, DIVIDER_RULE_RANGE, &range_start_part, &range_end_part);

	// extract start and end position of rule
	if (address->is_range)
	{
		// there is incorrect range syntax
		if (_r_obj_isstringempty2 (&range_start_part) || _r_obj_isstringempty2 (&range_end_part))
			return FALSE;

		_r_str_copystring (address->range_start, RTL_NUMBER_OF (address->range_start), &range_start_part);
		_r_str_copystring (address->range_end, RTL_NUMBER_OF (address->range_end), &range_end_part);
	}

	// check rule for port
	if (address->type == DATA_UNKNOWN)
	{
		address->type = DATA_TYPE_PORT;

		for (ULONG_PTR i = 0; i < length; i++)
		{
			if (!_r_str_isdigit (rule->buffer[i]) && rule->buffer[i] != DIVIDER_RULE_RANGE)
			{
				address->type = DATA_UNKNOWN;
				break;
			}
		}
	}

	if (address->type != DATA_UNKNOWN)
		return TRUE;

	types = NET_STRING_IP_ADDRESS | NET_STRING_IP_SERVICE | NET_STRING_IP_NETWORK | NET_STRING_IP_ADDRESS_NO_SCOPE | NET_STRING_IP_SERVICE_NO_SCOPE;

	// check rule for ip address
	if (address->is_range)
	{
		status = ParseNetworkString (address->range_start, types, NULL, NULL, NULL);

		if (status != ERROR_SUCCESS)
		{
			_r_log (LOG_LEVEL_INFO, NULL, L"ParseNetworkString", address->range_start, status);

			return FALSE;
		}

		status = ParseNetworkString (address->range_end, types, NULL, NULL, NULL);

		if (status != ERROR_SUCCESS)
		{
			_r_log (LOG_LEVEL_INFO, NULL, L"ParseNetworkString", address->range_end, status);

			return FALSE;
		}

		address->type = DATA_TYPE_IP;

		return TRUE;
	}
	else
	{
		_r_str_copystring (rule_string, RTL_NUMBER_OF (rule_string), (PR_STRINGREF)rule);

		status = ParseNetworkString (rule_string, types, NULL, NULL, NULL);

		if (status == ERROR_SUCCESS)
		{
			address->type = DATA_TYPE_IP;

			return TRUE;
		}
		else
		{
			_r_log (LOG_LEVEL_INFO, NULL, L"ParseNetworkString", rule_string, status);
		}
	}

	return FALSE;
}

_Success_ (return)
BOOLEAN _app_parserulestring (
	_In_opt_ PCR_STRINGREF rule,
	_Out_ PITEM_ADDRESS address
)
{
	R_STRINGREF sr;

	RtlZeroMemory (address, sizeof (ITEM_ADDRESS));

	if (_r_obj_isstringempty (rule))
		return TRUE;

	// parse rule string
	if (!_app_preparserulestring (rule, address))
		return FALSE;

	if (address->type == DATA_TYPE_PORT)
	{
		if (address->is_range)
		{
			// ...port range
			ULONG value_low, value_high;

			_r_obj_initializestringref (&sr, address->range_start);

			value_low = _r_str_toulong (&sr);

			_r_obj_initializestringref (&sr, address->range_end);

			value_high = _r_str_toulong (&sr);

			// validate before truncation, out-of-range input would otherwise wrap around (99999 -> 34463)
			if (value_low < 1 || value_low > 65535 || value_high < 1 || value_high > 65535)
				return FALSE;

			if (value_low >= value_high)
				return FALSE;

			address->range.valueLow.type = FWP_UINT16;
			address->range.valueLow.uint16 = (UINT16)value_low;

			address->range.valueHigh.type = FWP_UINT16;
			address->range.valueHigh.uint16 = (UINT16)value_high;

			return TRUE;
		}
		else
		{
			// ...port
			ULONG value = _r_str_toulong ((PR_STRINGREF)rule);

			if (value < 1 || value > 65535)
				return FALSE;

			address->port = (UINT16)value;

			return TRUE;
		}
	}
	else if (address->type == DATA_TYPE_IP)
	{
		return _app_parsenetworkstring (rule, address);
	}

	return TRUE;
}

_Ret_maybenull_
PR_STRING _app_resolveaddress (
	_In_ ADDRESS_FAMILY af,
	_In_ LPCVOID address
)
{
	PR_STRING arpa_string, string = NULL;
	PDNS_RECORD dns_records = NULL;
	ULONG arpa_hash;
	DNS_STATUS status;

	arpa_string = _app_formatarpa (af, address);
	arpa_hash = _r_str_gethash2 (&arpa_string->sr, TRUE);

	if (_app_getcachetable (cache_resolution, arpa_hash, &lock_cache_resolution, &string))
	{
		_r_obj_dereference (arpa_string);

		return string;
	}

	status = DnsQuery_W (arpa_string->buffer, DNS_TYPE_PTR, DNS_QUERY_NO_HOSTS_FILE | DNS_QUERY_NO_MULTICAST, NULL, &dns_records, NULL);

	if (status == ERROR_SUCCESS)
	{
		if (dns_records)
		{
			for (PDNS_RECORD dns_record = dns_records; dns_record; dns_record = dns_record->pNext)
			{
				if (dns_record->wType == DNS_TYPE_PTR)
				{
					string = _r_obj_createstring (dns_record->Data.PTR.pNameHost);
					break;
				}
			}

			DnsFree (dns_records, DnsFreeRecordList);
		}
	}

	_app_addcachetable (cache_resolution, arpa_hash, &lock_cache_resolution, _r_obj_referencesafe (string));

	_r_obj_dereference (arpa_string);

	return string;
}

PR_STRING _app_resolveaddress_interlocked (
	_In_ volatile PVOID_PTR string,
	_In_ ADDRESS_FAMILY af,
	_In_ LPCVOID address,
	_In_ BOOLEAN is_resolutionenabled
)
{
	PR_STRING current_string, new_string;

	current_string = (PR_STRING)_InterlockedCompareExchangePointer (string, NULL, NULL);

	if (current_string)
		return current_string;

	if (is_resolutionenabled)
	{
		new_string = _app_resolveaddress (af, address);

		if (!new_string)
			new_string = _r_obj_referenceemptystring ();
	}
	else
	{
		new_string = _r_obj_referenceemptystring ();
	}

	current_string = (PR_STRING)_InterlockedCompareExchangePointer (string, new_string, NULL);

	if (!current_string)
	{
		current_string = new_string;
	}
	else
	{
		_r_obj_dereference (new_string);
	}

	return current_string;
}

static HANDLE hmonitor_stop_event = NULL;

VOID _app_fileloggingenable (
	_In_ BOOLEAN is_enable
)
{
	if (is_enable && _r_config_getboolean_ex(L"IsEnableAppMonitor", FALSE, NULL))
	{
		// TODO! rewrite this and watch FS changes through NtNotifyChangeDirectoryFile, then read file hash!
		if (config.hmonitor_thread)
		{
			// a previous stop may still be in flight; wait briefly for it to exit
			if (_r_sys_waitforsingleobject (config.hmonitor_thread, _r_calc_seconds2milliseconds (10)) != STATUS_WAIT_0)
				return;

			NtClose (config.hmonitor_thread);
			config.hmonitor_thread = NULL;

			if (hmonitor_stop_event)
			{
				NtClose (hmonitor_stop_event);
				hmonitor_stop_event = NULL;
			}
		}

		if (hmonitor_stop_event)
		{
			NtClose (hmonitor_stop_event);
			hmonitor_stop_event = NULL;
		}

		NtCreateEvent (&hmonitor_stop_event, EVENT_ALL_ACCESS, NULL, NotificationEvent, FALSE);

		if (hmonitor_stop_event)
		{
			if (NT_SUCCESS (_r_sys_createthread (&config.hmonitor_thread, NtCurrentProcess (), (PUSER_THREAD_START_ROUTINE)&_app_timercallback, NULL, NULL, L"FileMonitor")))
				NtResumeThread (config.hmonitor_thread, NULL);
		}
	}
	else
	{
		if (config.hmonitor_thread)
		{
			if (hmonitor_stop_event)
				NtSetEvent (hmonitor_stop_event, NULL);

			// a monitor scan over large files can take a while; never block the
			// ui thread forever on it
			if (_r_sys_waitforsingleobject (config.hmonitor_thread, _r_calc_seconds2milliseconds (10)) == STATUS_WAIT_0)
			{
				NtClose (config.hmonitor_thread);
				config.hmonitor_thread = NULL;

				if (hmonitor_stop_event)
				{
					NtClose (hmonitor_stop_event);
					hmonitor_stop_event = NULL;
				}
			}
			// else: keep the handles; the stop event stays signaled and the thread
			// exits at its next check. a later call waits for it and reaps them.
		}
	}
}

// snapshot of app entries whose on-disk binary changed between the file
// monitor scan and the deferred exclusive write phase. the list holds its
// own references so entries stay valid even if a concurrent profile reload
// or the netevent collector frees them meanwhile
typedef struct _MONITOR_CHANGEDAPP
{
	PITEM_APP ptr_app;

	PR_STRING hash; // NULL = only refresh the baseline (content unchanged)
	PR_ARRAY destroy_guids;

	FILE_IDENTITY identity;

	ULONG app_hash;
	ENUM_TYPE_DATA type;
} MONITOR_CHANGEDAPP, *PMONITOR_CHANGEDAPP;

static VOID NTAPI _monitor_changedapp_cleanup (
	_In_ PVOID data
)
{
	PMONITOR_CHANGEDAPP item = (PMONITOR_CHANGEDAPP)data;

	if (item)
	{
		if (item->hash)
			_r_obj_dereference (item->hash);

		if (item->destroy_guids)
			_r_obj_dereference (item->destroy_guids);

		// item->ptr_app is always initialized for queued items
		if (item->ptr_app)
			_r_obj_dereference (item->ptr_app);

		_r_mem_free (item);
	}
}

VOID NTAPI _app_timercallback (
	_In_opt_ PVOID context
)
{
	PITEM_APP ptr_app;
	PITEM_APP ptr_check;
	HWND hwnd;
	PR_STRING string;
	PR_STRING current_hash;
	PR_LIST scan_list;
	PR_LIST updates;
	PMONITOR_CHANGEDAPP item;
	HANDLE hfile;
	FILE_IDENTITY identity;
	ULONG_PTR enum_key;
	ULONG_PTR list_idx;
	BOOLEAN is_present;
	BOOLEAN is_disabled;
	BOOLEAN is_same;
	BOOLEAN is_baseline_same;
	NTSTATUS status;

	UNREFERENCED_PARAMETER (context);

	while (TRUE)
	{
		if (hmonitor_stop_event && _r_sys_waitforsingleobject (hmonitor_stop_event, 0) == STATUS_WAIT_0)
			break;

		scan_list = _r_obj_createlist (0x10, &_r_obj_dereference);
		updates = NULL;

		_r_queuedlock_acquireshared (&lock_apps);

		enum_key = 0;

		while (_r_obj_enumhashtablepointer (apps_table, (PVOID_PTR)&ptr_app, NULL, &enum_key))
		{
			if (!ptr_app->hash || !_app_isappvalidbinary (ptr_app->real_path) || !_app_isappused (ptr_app))
				continue;

			_r_obj_addlistitem (scan_list, _r_obj_reference (ptr_app));
		}

		_r_queuedlock_releaseshared (&lock_apps);

		for (list_idx = 0; list_idx < _r_obj_getlistsize (scan_list); list_idx++)
		{
			ptr_app = (PITEM_APP)_r_obj_getlistitem (scan_list, list_idx);

			if (!ptr_app || !ptr_app->real_path)
				continue;

			if (hmonitor_stop_event && _r_sys_waitforsingleobject (hmonitor_stop_event, 0) == STATUS_WAIT_0)
				break;

			status = _r_fs_openfile (&ptr_app->real_path->sr, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE | FILE_SHARE_WRITE, 0, FALSE, &hfile);

			if (!NT_SUCCESS (status))
				continue;

			if (!_app_get_file_identity (hfile, &identity))
			{
				NtClose (hfile);

				continue;
			}

			_r_queuedlock_acquireshared (&lock_apps);

			is_baseline_same = ptr_app->has_monitor_baseline && _app_file_identity_equal (&identity, &ptr_app->monitor_identity);

			_r_queuedlock_releaseshared (&lock_apps);

			if (is_baseline_same)
			{
				NtClose (hfile);

				continue;
			}

			// fingerprint changed: compute the content hash using the same handle
			{
				FILE_IDENTITY identity_after;

				status = _r_crypt_getfilehash (BCRYPT_SHA256_ALGORITHM, NULL, hfile, &string);

				if (NT_SUCCESS (status))
				{
					// the file must not change while we compute its hash
					if (!_app_get_file_identity (hfile, &identity_after) ||
						!_app_file_identity_equal (&identity, &identity_after))
					{
						_r_obj_dereference (string);

						NtClose (hfile);

						continue;
					}
				}
			}

			NtClose (hfile);

			if (!NT_SUCCESS (status))
				continue; // keep the old baseline and retry on the next scan

			_r_queuedlock_acquireshared (&lock_apps);

			current_hash = ptr_app->hash ? _r_obj_reference (ptr_app->hash) : NULL;

			_r_queuedlock_releaseshared (&lock_apps);

			is_same = (current_hash && _r_str_isequal (&current_hash->sr, &string->sr, TRUE));

			if (current_hash)
				_r_obj_dereference (current_hash);

			item = (PMONITOR_CHANGEDAPP)_r_mem_allocatesafe (sizeof (MONITOR_CHANGEDAPP));

			if (item)
			{
				item->ptr_app = (PITEM_APP)_r_obj_reference (ptr_app);
				item->identity = identity;
				item->destroy_guids = NULL;
				item->app_hash = ptr_app->app_hash;
				item->type = ptr_app->type;

				if (is_same)
				{
					_r_obj_dereference (string);

					item->hash = NULL;
				}
				else
				{
					item->hash = string;
				}

				if (!updates)
					updates = _r_obj_createlist (0x02, _monitor_changedapp_cleanup);

				_r_obj_addlistitem (updates, item);
			}
			else
			{
				_r_obj_dereference (string);
			}
		}

		_r_obj_dereference (scan_list);

		if (updates)
		{
			for (list_idx = 0; list_idx < _r_obj_getlistsize (updates); list_idx++)
			{
				item = (PMONITOR_CHANGEDAPP)_r_obj_getlistitem (updates, list_idx);

				if (!item)
					continue;

				_r_queuedlock_acquireexclusive (&lock_apps);

				ptr_check = (PITEM_APP)_r_obj_findhashtablepointer (apps_table, item->app_hash);

				is_present = (ptr_check && ptr_check == item->ptr_app);

				if (ptr_check)
					_r_obj_dereference (ptr_check);

				is_disabled = FALSE;

				if (is_present)
				{
					BOOLEAN is_apply = TRUE;

					if (item->hash && !_r_obj_isempty (item->ptr_app->guids))
					{
						item->destroy_guids = _r_obj_createarray (sizeof (GUID), _r_obj_getarraysize (item->ptr_app->guids), NULL);

						if (item->destroy_guids)
							_r_obj_addarrayitems (item->destroy_guids, item->ptr_app->guids->items, item->ptr_app->guids->count);
						else
							is_apply = FALSE;
					}

					if (is_apply)
					{
						item->ptr_app->monitor_identity = item->identity;
						item->ptr_app->has_monitor_baseline = TRUE;

						if (item->hash)
						{
							_r_obj_movereference ((PVOID_PTR)&item->ptr_app->hash, item->hash);

							item->hash = NULL;

							item->ptr_app->is_enabled = FALSE;

							if (item->destroy_guids)
								_r_obj_cleararray (item->ptr_app->guids);

							is_disabled = TRUE;
						}
					}
				}

				_r_queuedlock_releaseexclusive (&lock_apps);

				if (is_disabled)
				{
					if (item->destroy_guids)
					{
						if (_wfp_isfiltersinstalled ())
							_wfp_destroyfilters_array (_wfp_getenginehandle (), item->destroy_guids, DBG_ARG);

						_r_obj_dereference (item->destroy_guids);

						item->destroy_guids = NULL;
					}

					_app_signature_invalidate (item->app_hash);

					// persist the disabled state and the new hash, otherwise the
					// app comes back enabled on the next startup
					_app_profile_save_deferred ();

					hwnd = _r_app_gethwnd ();

					if (hwnd)
						PostMessageW (hwnd, WM_UPDATEAPPITEM, (WPARAM)item->app_hash, (LPARAM)_app_listview_getbytype (item->type));
				}
			}

			_r_obj_dereference (updates);
		}

		if (hmonitor_stop_event && _r_sys_waitforsingleobject (hmonitor_stop_event, _r_calc_minutes2milliseconds (10)) == STATUS_WAIT_0)
			break;
	}
}

VOID _app_refreshfileinformation (
	_In_ PR_STRING path,
	_In_ ULONG app_hash,
	_In_ ENUM_TYPE_DATA type,
	_In_ INT listview_id
)
{
	PITEM_APP_INFO ptr_app_info;

	ptr_app_info = _app_getappinfobyhash2 (app_hash);

	if (ptr_app_info)
	{
		_r_queuedlock_acquireexclusive (&lock_cache_information);

		ptr_app_info->is_loaded = FALSE;

		if (ptr_app_info->is_queued)
			ptr_app_info->is_refresh_pending = 1;

		_r_queuedlock_releaseexclusive (&lock_cache_information);

		_r_obj_dereference (ptr_app_info);
	}

	_app_getfileinformation (path, app_hash, type, listview_id);
}

VOID _app_getfileinformation (
	_In_ PR_STRING path,
	_In_ ULONG app_hash,
	_In_ ENUM_TYPE_DATA type,
	_In_ INT listview_id
)
{
	PITEM_APP_INFO ptr_app_info;

	if (_r_obj_isstringempty (path))
		return;

	ptr_app_info = _app_getappinfobyhash2 (app_hash);

	if (!ptr_app_info)
	{
		ptr_app_info = (PITEM_APP_INFO)_r_obj_allocate (sizeof (ITEM_APP_INFO), &_app_dereferenceappinfo);

		ptr_app_info->path = _r_obj_reference (path);
		ptr_app_info->app_hash = app_hash;
		ptr_app_info->type = type;
		ptr_app_info->listview_id = listview_id;

		_r_queuedlock_acquireexclusive (&lock_cache_information);
		_r_obj_addhashtablepointer (cache_information, app_hash, _r_obj_reference (ptr_app_info));
		_r_queuedlock_releaseexclusive (&lock_cache_information);
	}

	// check for binary path is valid
	if (_app_isappvalidbinary (path))
	{
		BOOLEAN is_queue;

		_r_queuedlock_acquireexclusive (&lock_cache_information);

		is_queue = (!ptr_app_info->is_loaded && ptr_app_info->is_queued == 0);

		if (is_queue)
			ptr_app_info->is_queued = 1;

		_r_queuedlock_releaseexclusive (&lock_cache_information);

		if (is_queue)
		{
			// single in-flight item per app: the worker clears is_queued on exit
			// and re-queues itself when a refresh arrived in the meantime
			_r_workqueue_queueitem (&file_queue, &_app_queue_fileinformation, ptr_app_info);
		}
		else
		{
			_r_obj_dereference (ptr_app_info);
		}
	}
	else
	{
		_r_obj_dereference (ptr_app_info); // cleanup!
	}
}

VOID _app_queue_resolver (
	_In_ HWND hwnd,
	_In_ INT listview_id,
	_In_ ULONG hash_code,
	_In_ PVOID base_address
)
{
	PITEM_CONTEXT context;

	context = (PITEM_CONTEXT)_r_freelist_allocateitem (&context_free_list);

	context->hwnd = hwnd;
	context->listview_id = listview_id;
	context->lparam = hash_code;
	context->base_address = _r_obj_reference (base_address);

	_r_workqueue_queueitem (&resolver_queue, &_app_queue_resolveinformation, context);
}

VOID NTAPI _app_queue_fileinformation (
	_In_ PVOID arglist
)
{
	PITEM_APP_INFO ptr_app_info;
	HANDLE hfile;
	HWND hwnd;
	NTSTATUS status;
	BOOLEAN is_loaded;

	ptr_app_info = (PITEM_APP_INFO)arglist;

	_r_queuedlock_acquireexclusive (&lock_cache_information);

	is_loaded = ptr_app_info->is_loaded;

	if (is_loaded)
		ptr_app_info->is_queued = 0;

	_r_queuedlock_releaseexclusive (&lock_cache_information);

	if (is_loaded)
	{
		_r_obj_dereference (ptr_app_info);
		return;
	}

	hwnd = _r_app_gethwnd ();

	status = _r_fs_openfile (&ptr_app_info->path->sr, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE | FILE_SHARE_WRITE, 0, FALSE, &hfile);

	if (!NT_SUCCESS (status))
	{
		if (status != STATUS_OBJECT_NAME_NOT_FOUND && status != STATUS_OBJECT_PATH_NOT_FOUND && status != STATUS_ACCESS_DENIED)
			_r_log (LOG_LEVEL_ERROR, NULL, L"_r_fs_openfile", ptr_app_info->path->buffer, status);

		_r_queuedlock_acquireexclusive (&lock_cache_information);

		ptr_app_info->is_queued = 0; // allow a later retry
		ptr_app_info->is_refresh_pending = 0;

		_r_queuedlock_releaseexclusive (&lock_cache_information);

		_r_obj_dereference (ptr_app_info);
		return;
	}

	// query app icon
	_app_getfileicon (ptr_app_info);

	// query version info
	_app_getfileversioninfo (ptr_app_info);

	// query sha256 info
	if (_r_config_getboolean_ex(L"IsHashesEnabled", FALSE, NULL))
		_app_getfilehashinfo (hfile, ptr_app_info->app_hash);

	// redraw listview
	if (hwnd && _r_wnd_isvisible (hwnd, FALSE) && ptr_app_info->listview_id != 0)
		_app_listview_queueredraw (hwnd, ptr_app_info->listview_id);

	NtClose (hfile);

	{
		BOOLEAN is_requeue = FALSE;

		_r_queuedlock_acquireexclusive (&lock_cache_information);

		ptr_app_info->is_loaded = TRUE;
		ptr_app_info->is_queued = 0;

		if (ptr_app_info->is_refresh_pending)
		{
			ptr_app_info->is_refresh_pending = 0;
			ptr_app_info->is_loaded = FALSE;
			ptr_app_info->is_queued = 1;

			is_requeue = TRUE;
		}

		_r_queuedlock_releaseexclusive (&lock_cache_information);

		if (is_requeue)
		{
			_r_workqueue_queueitem (&file_queue, &_app_queue_fileinformation, ptr_app_info);
			return;
		}
	}

	_r_obj_dereference (ptr_app_info);
}

VOID NTAPI _app_queue_notifyinformation (
	_In_ PVOID arglist
)
{
	PR_STRING address_str, host_str = NULL, signature_str = NULL;
	PITEM_NOTIFYINFO ptr_info;
	PITEM_CONTEXT context;
	PITEM_LOG ptr_log;
	HWND hnotify;
	HICON hicon;

	context = (PITEM_CONTEXT)arglist;

	ptr_log = (PITEM_LOG)context->base_address;

	// query notification host name
	if (_r_config_getboolean_ex(L"IsNetworkResolutionsEnabled", TRUE, NULL))
	{
		host_str = _app_resolveaddress_interlocked ((volatile PVOID_PTR)&ptr_log->remote_host_str, ptr_log->af, &ptr_log->remote_addr, TRUE);
		host_str = _r_obj_reference (host_str);
	}

	// query signature
	if (_r_config_getboolean_ex(L"IsCertificatesEnabled", TRUE, NULL))
	{
		_app_signature_verify_sync (ptr_log->app_hash, &signature_str);

		if (!signature_str)
		{
			ENUM_SIGNATURE_STATE signature_state = _app_getsignaturestate (ptr_log->app_hash);
			ULONG string_id;

			if (signature_state == SIGNATURE_SIGNED)
			{
				// verified signature without an extractable display name
				string_id = IDS_SIGN_SIGNED;
			}
			else if (signature_state == SIGNATURE_UNSIGNED)
			{
				string_id = IDS_SIGN_UNSIGNED;
			}
			else if (signature_state == SIGNATURE_QUEUED || signature_state == SIGNATURE_VERIFYING)
			{
				string_id = IDS_SIGN_VERIFYING;
			}
			else if (signature_state == SIGNATURE_UNKNOWN)
			{
				// an app without verifiable file info (service/uwp) never gets verified
				PITEM_APP_INFO ptr_app_info = _app_getappinfobyhash2 (ptr_log->app_hash);

				if (ptr_app_info)
				{
					_r_obj_dereference (ptr_app_info);

					string_id = IDS_SIGN_VERIFYING;
				}
				else
				{
					string_id = IDS_SIGN_UNSIGNED;
				}
			}
			else
			{
				string_id = IDS_SIGN_ERROR;
			}

			_r_obj_movereference ((PVOID_PTR)&signature_str, _r_locale_getstring_ex (string_id));
		}
	}
	else
	{
		_r_obj_movereference ((PVOID_PTR)&signature_str, _r_locale_getstring_ex (IDS_SIGN_UNSIGNED));
	}

	// query file icon
	hicon = _app_icons_getsafeapp_hicon (ptr_log->app_hash);

	// query address string
	address_str = _app_formataddress (ptr_log->af, ptr_log->protocol, &ptr_log->remote_addr, 0, FMTADDR_USE_PROTOCOL);

	if (_r_obj_isstringempty (address_str))
		_r_obj_movereference ((PVOID_PTR)&address_str, _r_locale_getstring_ex (IDS_STATUS_EMPTY));

	if (_r_obj_isstringempty (host_str))
		_r_obj_movereference ((PVOID_PTR)&host_str, _r_locale_getstring_ex (IDS_STATUS_EMPTY));

	// Note: we intentionally do not touch the notification window (or its context) from
	// this worker thread; all ui updates are marshalled to the window thread to avoid
	// use-after-free races with DestroyWindow (_app_notify_destroy).

	hnotify = (HWND)_InterlockedCompareExchangePointer ((volatile PVOID_PTR)&config.hnotification, NULL, NULL);

	if (hnotify && IsWindow (hnotify))
	{
		ptr_info = (PITEM_NOTIFYINFO)_r_mem_allocate (sizeof (ITEM_NOTIFYINFO));

		if (ptr_info)
		{
			ptr_info->hicon = hicon;
			ptr_info->signature_str = signature_str;
			ptr_info->address_str = address_str;
			ptr_info->host_str = host_str;
			ptr_info->app_hash = ptr_log->app_hash;

			hicon = NULL;
			signature_str = NULL;
			address_str = NULL;
			host_str = NULL;

			// transfer ownership; the target window frees the info on success,
			// we free it ourselves on failure (window is already destroyed)
			if (!SendMessageW (hnotify, WM_NOTIFYINFO, 0, (LPARAM)ptr_info))
				_app_notifyinfo_free (ptr_info);
		}
	}

	_r_freelist_deleteitem (&context_free_list, context);

	if (hicon)
		DestroyIcon (hicon);

	if (signature_str)
		_r_obj_dereference (signature_str);

	if (address_str)
		_r_obj_dereference (address_str);

	if (host_str)
		_r_obj_dereference (host_str);

	_r_obj_dereference (ptr_log);
}

VOID NTAPI _app_queue_resolveinformation (
	_In_ PVOID arglist
)
{
	PITEM_NETWORK ptr_network;
	PITEM_CONTEXT context;
	PITEM_LOG ptr_log;
	BOOLEAN is_resolutionenabled;

	context = (PITEM_CONTEXT)arglist;

	is_resolutionenabled = _r_config_getboolean_ex(L"IsNetworkResolutionsEnabled", TRUE, NULL);

	switch (context->listview_id)
	{
		case IDC_LOG:
		{
			ptr_log = (PITEM_LOG)context->base_address;

			_app_resolveaddress_interlocked ((volatile PVOID_PTR)&ptr_log->remote_host_str, ptr_log->af, &ptr_log->remote_addr, is_resolutionenabled);
			_app_resolveaddress_interlocked ((volatile PVOID_PTR)&ptr_log->local_host_str, ptr_log->af, &ptr_log->local_addr, is_resolutionenabled);

			break;
		}

		case IDC_NETWORK:
		{
			ptr_network = (PITEM_NETWORK)context->base_address;

			_app_formataddress_interlocked ((volatile PVOID_PTR)&ptr_network->remote_addr_str, ptr_network->af, &ptr_network->remote_addr);
			_app_formataddress_interlocked ((volatile PVOID_PTR)&ptr_network->local_addr_str, ptr_network->af, &ptr_network->local_addr);

			_app_resolveaddress_interlocked ((volatile PVOID_PTR)&ptr_network->remote_host_str, ptr_network->af, &ptr_network->remote_addr, is_resolutionenabled);
			_app_resolveaddress_interlocked ((volatile PVOID_PTR)&ptr_network->local_host_str, ptr_network->af, &ptr_network->local_addr, is_resolutionenabled);

			break;
		}
	}

	// redraw listview
	if (_r_wnd_isvisible (context->hwnd, FALSE))
		_r_listview_redraw (context->hwnd, context->listview_id);

	_r_obj_dereference (context->base_address);

	_r_freelist_deleteitem (&context_free_list, context);
}

BOOLEAN _app_wufixenabled ()
{
	if (!_r_config_getboolean_ex(L"IsWUFixEnabled", FALSE, NULL))
		return FALSE;

	return _r_fs_isexists (&config.wusvc_path->sr);
}

VOID _app_wufixhelper (
	_In_ SC_HANDLE hsvcmgr,
	_In_ LPCWSTR service_name,
	_In_ LPCWSTR k_value,
	_In_ BOOLEAN is_enable
)
{
	SERVICE_STATUS svc_status;
	WCHAR reg_key[0x80], reg_value[0x80];
	PR_STRING image_path;
	SC_HANDLE hsvc;
	HANDLE hkey;
	BOOLEAN is_enabled = FALSE;
	NTSTATUS status;

	_r_str_printf (reg_key, RTL_NUMBER_OF (reg_key), L"SYSTEM\\CurrentControlSet\\Services\\%s", service_name);

	status = _r_reg_openkey (HKEY_LOCAL_MACHINE, reg_key, 0, KEY_READ | KEY_WRITE, &hkey);

	if (!NT_SUCCESS (status))
	{
		_r_log (LOG_LEVEL_INFO, NULL, L"_r_reg_openkey", reg_key, status);
		return;
	}

	// query service path
	status = _r_reg_querystring (hkey, L"ImagePath", &image_path, NULL);

	if (NT_SUCCESS (status))
	{
		if (_r_str_isstartswith2 (&image_path->sr, is_enable ? L"%systemroot%\\system32\\wusvc.exe" : L"%systemroot%\\system32\\svchost.exe", TRUE))
			is_enabled = TRUE;

		_r_obj_dereference (image_path);
	}

	// set new image path
	_r_str_printf (reg_value, RTL_NUMBER_OF (reg_value), L"%%systemroot%%\\system32%s -k %s -p", is_enable ? PATH_WUSVC : PATH_SVCHOST, k_value);

	_r_reg_setvalue (hkey, L"ImagePath", REG_EXPAND_SZ, reg_value, (ULONG)(_r_str_getlength (reg_value) * sizeof (WCHAR) + sizeof (UNICODE_NULL)));

	// restart service
	if (is_enable != is_enabled)
	{
		hsvc = OpenServiceW (hsvcmgr, service_name, SERVICE_START | SERVICE_STOP | SERVICE_QUERY_STATUS);

		if (hsvc)
		{
			if (QueryServiceStatus (hsvc, &svc_status))
			{
				if (svc_status.dwCurrentState != SERVICE_STOPPED && svc_status.dwCurrentState != SERVICE_STOP_PENDING)
					ControlService (hsvc, SERVICE_CONTROL_STOP, &svc_status);
			}

			CloseServiceHandle (hsvc);
		}
	}

	NtClose (hkey);
}

VOID _app_wufixenable (
	_In_ HWND hwnd,
	_In_ BOOLEAN is_enable
)
{
	SC_HANDLE hsvcmgr;
	PITEM_APP ptr_app;
	PR_LIST rules;
	NTSTATUS status;

	hsvcmgr = OpenSCManagerW (NULL, NULL, SC_MANAGER_CONNECT | SERVICE_QUERY_STATUS | SERVICE_START | SERVICE_STOP);

	if (!hsvcmgr)
		return;

	if (is_enable)
	{
		if (_r_fs_isexists (&config.wusvc_path->sr))
			_r_fs_deletefile (&config.wusvc_path->sr, NULL);

		// TODO: windows cannot create symbolic link for another symlink, rewrite this
		status = _r_fs_createhardlink (&config.wusvc_path->sr, &config.svchost_path->sr);

		if (!NT_SUCCESS (status))
			_r_fs_copyfile (&config.svchost_path->sr, &config.wusvc_path->sr, FALSE);

		ptr_app = _app_addapplication (hwnd, DATA_UNKNOWN, config.wusvc_path, NULL, NULL);

		if (ptr_app)
		{
			_app_setappinfo (ptr_app, INFO_IS_ENABLED, LongToPtr (TRUE));
			_app_setappinfo (ptr_app, INFO_IS_UNDELETABLE, LongToPtr (TRUE));

			rules = _r_obj_createlist (0x02, NULL);

			_r_obj_addlistitem_ex(rules, ptr_app, NULL);

			_wfp_createappfilters (_wfp_getenginehandle (), rules, DBG_ARG, FALSE);

			_r_obj_dereference (ptr_app);
			_r_obj_dereference (rules);
		}
	}
	else
	{
		if (_r_fs_isexists (&config.wusvc_path->sr))
		{
			ptr_app = _app_getappitem (_r_str_gethash2 (&config.wusvc_path->sr, TRUE));

			if (ptr_app)
			{
				_app_setappinfo (ptr_app, INFO_DISABLE, LongToPtr (FALSE));
				_app_setappinfo (ptr_app, INFO_IS_UNDELETABLE, LongToPtr (FALSE));

				_r_obj_dereference (ptr_app);
			}

			_r_fs_deletefile (&config.wusvc_path->sr, NULL);
		}
	}

	_app_wufixhelper (hsvcmgr, L"wuauserv", L"netsvcs", is_enable);
	_app_wufixhelper (hsvcmgr, L"DoSvc", L"NetworkService", is_enable);
	_app_wufixhelper (hsvcmgr, L"UsoSvc", L"netsvcs", is_enable);

	_r_config_setboolean_ex(L"IsWUFixEnabled", is_enable, NULL);

	CloseServiceHandle (hsvcmgr);
}
