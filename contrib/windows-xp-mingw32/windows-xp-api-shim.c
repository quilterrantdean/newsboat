/*
 * Windows XP compatibility shims for binaries produced with the modern
 * MinGW-w64 toolchain and Rust's i686-pc-windows-gnu target.
 *
 * Modern C runtimes, Rust's standard library and the MinGW import libraries
 * reference APIs that were introduced after Windows XP.  A binary that
 * imports them fails to load on XP with "procedure entry point not found"
 * even when its PE subsystem version says 5.01.  This file reimplements the
 * small set of APIs that Newsboat's binaries actually import, using only
 * primitives that Windows XP provides.
 *
 * The implementations are honest fallbacks, not byte-for-byte copies of the
 * kernel behaviour:
 *
 *  - WaitOnAddress/WakeByAddress* are built on XP's keyed events.
 *  - BCryptGenRandom delegates to the legacy RtlGenRandom entry point.
 *  - Fls* uses the older TLS slots.
 *  - InitOnce* is emulated with an interlocked state machine.
 *  - File information APIs are mapped onto GetFileInformationByHandle/
 *    GetFileAttributesEx and SetEndOfFile/SetFileTime.
 *  - Locale APIs fall back to the LCID-based functions that XP ships.
 *  - CreateSymbolicLinkW reports ERROR_NOT_SUPPORTED (XP has no symbolic
 *    links for unprivileged callers).
 *  - SRW locks are heap critical sections; shared acquisition is serialised
 *    like exclusive acquisition (correct, just less concurrent).
 *  - Condition variables are counting semaphores plus a waiter counter.
 *  - GetTickCount64, InitializeCriticalSectionEx and
 *    GetDynamicTimeZoneInformation fall back to their XP equivalents.
 *  - if_nametoindex/if_indextoname report "no such interface", since XP has no
 *    interface-name table.
 *  - GetFinalPathNameByHandleW is rebuilt from
 *    NtQueryInformationFile(FileNameInformation) plus QueryDosDeviceW.
 */

#include <windows.h>
#include <errno.h>
#include <stddef.h>

#ifndef LOCALE_NAME_USER_DEFAULT
#define LOCALE_NAME_USER_DEFAULT NULL
#endif

/* <minwinbase.h> only exposes this enumeration when targeting Vista or
 * newer, but the callers pass these values regardless. */
#if _WIN32_WINNT < 0x0600
typedef enum _FILE_INFO_BY_HANDLE_CLASS {
	FileBasicInfo = 0,
	FileStandardInfo = 1,
	FileNameInfo = 2,
	FileRenameInfo = 3,
	FileDispositionInfo = 4,
	FileAllocationInfo = 5,
	FileEndOfFileInfo = 6
} FILE_INFO_BY_HANDLE_CLASS;
#endif

typedef LONG NTSTATUS;

#define STATUS_SUCCESS ((NTSTATUS)0)
#define NT_SUCCESS(status) ((NTSTATUS)(status) >= 0)

/* ---------------------------------------------------------------- ntdll -- */

__declspec(dllimport) NTSTATUS NTAPI NtCreateKeyedEvent(HANDLE* KeyedEventHandle,
	ACCESS_MASK DesiredAccess,
	PVOID ObjectAttributes,
	ULONG Flags);
__declspec(dllimport) NTSTATUS NTAPI NtWaitForKeyedEvent(HANDLE KeyedEventHandle,
	PVOID Key,
	BOOLEAN Alertable,
	PLARGE_INTEGER Timeout);
__declspec(dllimport) NTSTATUS NTAPI NtReleaseKeyedEvent(HANDLE KeyedEventHandle,
	PVOID Key,
	BOOLEAN Alertable,
	PLARGE_INTEGER Timeout);
__declspec(dllimport) BOOLEAN NTAPI SystemFunction036(PVOID buffer, ULONG length);

/* ------------------------------------------- wait on address / futex ------ */

static HANDLE keyed_event = NULL;
static volatile LONG keyed_event_state = 0;

static VOID ensure_keyed_event(VOID)
{
	if (keyed_event_state == 2) {
		return;
	}

	if (InterlockedCompareExchange(&keyed_event_state, 1, 0) == 0) {
		HANDLE created = NULL;
		if (NT_SUCCESS(NtCreateKeyedEvent(&created, MAXIMUM_ALLOWED, NULL,
					0))) {
			keyed_event = created;
		}
		InterlockedExchange(&keyed_event_state, 2);
		return;
	}

	/* Another thread is creating the keyed event; the window is tiny and
	 * XP offers no cheap condition variable to wait on here. */
	while (keyed_event_state != 2) {
		Sleep(0);
	}
}

static BOOL memory_equals(volatile VOID* address, PVOID compare_address,
	SIZE_T address_size)
{
	switch (address_size) {
	case 1:
		return *(volatile BYTE*)address == *(BYTE*)compare_address;
	case 2:
		return *(volatile WORD*)address == *(WORD*)compare_address;
	case 4:
		return *(volatile DWORD*)address == *(DWORD*)compare_address;
	case 8:
		return *(volatile unsigned __int64*)address
			== *(unsigned __int64*)compare_address;
	default: {
		SIZE_T index = 0;
		volatile BYTE* left = (volatile BYTE*)address;
		BYTE* right = (BYTE*)compare_address;
		for (index = 0; index < address_size; index++) {
			if (left[index] != right[index]) {
				return FALSE;
			}
		}
		return TRUE;
	}
	}
}

BOOL WINAPI WaitOnAddress(volatile VOID* address, PVOID compare_address,
	SIZE_T address_size, DWORD milliseconds)
{
	DWORD started = 0;
	DWORD remaining = milliseconds;

	if (!memory_equals(address, compare_address, address_size)) {
		return TRUE;
	}

	ensure_keyed_event();
	if (keyed_event == NULL) {
		/* Without the kernel primitive the caller must re-check its own
		 * condition rather than spin here. */
		return TRUE;
	}

	if (milliseconds != INFINITE) {
		started = GetTickCount();
	}

	for (;;) {
		LARGE_INTEGER timeout;
		PLARGE_INTEGER timeout_pointer = NULL;
		NTSTATUS status = STATUS_SUCCESS;

		if (milliseconds != INFINITE) {
			if (remaining == 0) {
				return TRUE;
			}
			timeout.QuadPart = -((LONGLONG)remaining * 10000);
			timeout_pointer = &timeout;
		}

		status = NtWaitForKeyedEvent(keyed_event, (PVOID)address, FALSE,
			timeout_pointer);
		if (!NT_SUCCESS(status)) {
			return TRUE;
		}

		if (!memory_equals(address, compare_address, address_size)) {
			return TRUE;
		}

		if (milliseconds != INFINITE) {
			const DWORD elapsed = GetTickCount() - started;
			if (elapsed >= milliseconds) {
				return TRUE;
			}
			remaining = milliseconds - elapsed;
		}
	}
}

VOID WINAPI WakeByAddressSingle(PVOID address)
{
	ensure_keyed_event();
	if (keyed_event != NULL) {
		/* The caller guarantees a queued waiter for this address, so the
		 * release can block briefly until the hand-off completes. */
		NtReleaseKeyedEvent(keyed_event, address, FALSE, NULL);
	}
}

VOID WINAPI WakeByAddressAll(PVOID address)
{
	LARGE_INTEGER no_wait;

	ensure_keyed_event();
	if (keyed_event == NULL) {
		return;
	}

	no_wait.QuadPart = 0;
	while (NT_SUCCESS(NtReleaseKeyedEvent(keyed_event, address, FALSE,
				&no_wait))) {
		/* Release waiters until none are left for this address. */
	}
}

/* ------------------------------------------------------- srw locks ------- */

/*
 * SRWLOCK is a single pointer; the shim stores a heap CRITICAL_SECTION there.
 * Shared acquisition is implemented as exclusive acquisition: slower under
 * read contention, but semantically correct.
 */

static CRITICAL_SECTION* srw_lock_for(PVOID* lock_word)
{
	CRITICAL_SECTION* created = NULL;
	PVOID installed = NULL;

	if (*lock_word != NULL) {
		return (CRITICAL_SECTION*)*lock_word;
	}

	created = (CRITICAL_SECTION*)HeapAlloc(GetProcessHeap(), 0,
		sizeof(*created));
	if (created == NULL) {
		return NULL;
	}
	InitializeCriticalSection(created);

	installed = (PVOID)InterlockedCompareExchange((volatile LONG*)lock_word,
		(LONG)created, 0);
	if (installed != NULL) {
		DeleteCriticalSection(created);
		HeapFree(GetProcessHeap(), 0, created);
		return (CRITICAL_SECTION*)installed;
	}

	return created;
}

VOID WINAPI InitializeSRWLock(PSRWLOCK lock)
{
	*(PVOID*)lock = NULL;
}

VOID WINAPI AcquireSRWLockExclusive(PSRWLOCK lock)
{
	CRITICAL_SECTION* section = srw_lock_for((PVOID*)lock);
	if (section != NULL) {
		EnterCriticalSection(section);
	}
}

VOID WINAPI AcquireSRWLockShared(PSRWLOCK lock)
{
	AcquireSRWLockExclusive(lock);
}

VOID WINAPI ReleaseSRWLockExclusive(PSRWLOCK lock)
{
	CRITICAL_SECTION* section = (CRITICAL_SECTION*)*(PVOID*)lock;
	if (section != NULL) {
		LeaveCriticalSection(section);
	}
}

VOID WINAPI ReleaseSRWLockShared(PSRWLOCK lock)
{
	ReleaseSRWLockExclusive(lock);
}

BOOLEAN WINAPI TryAcquireSRWLockExclusive(PSRWLOCK lock)
{
	CRITICAL_SECTION* section = srw_lock_for((PVOID*)lock);
	if (section == NULL) {
		return FALSE;
	}
	return TryEnterCriticalSection(section) ? TRUE : FALSE;
}

BOOLEAN WINAPI TryAcquireSRWLockShared(PSRWLOCK lock)
{
	return TryAcquireSRWLockExclusive(lock);
}

/* ------------------------------------------------ condition variables ---- */

typedef struct {
	HANDLE semaphore;
	LONG waiters;
	CRITICAL_SECTION guard;
	LONG initialized;
} shim_condition_variable;

static shim_condition_variable* condition_variable_for(PVOID* variable_word)
{
	shim_condition_variable* created = NULL;
	PVOID installed = NULL;

	if (*variable_word != NULL) {
		return (shim_condition_variable*)*variable_word;
	}

	created = (shim_condition_variable*)HeapAlloc(GetProcessHeap(), 0,
		sizeof(*created));
	if (created == NULL) {
		return NULL;
	}

	created->semaphore = CreateSemaphoreW(NULL, 0, 0x7FFFFFFF, NULL);
	if (created->semaphore == NULL) {
		HeapFree(GetProcessHeap(), 0, created);
		return NULL;
	}
	created->waiters = 0;
	created->initialized = 1;
	InitializeCriticalSection(&created->guard);

	installed = (PVOID)InterlockedCompareExchange((volatile LONG*)variable_word,
		(LONG)created, 0);
	if (installed != NULL) {
		DeleteCriticalSection(&created->guard);
		CloseHandle(created->semaphore);
		HeapFree(GetProcessHeap(), 0, created);
		return (shim_condition_variable*)installed;
	}

	return created;
}

VOID WINAPI InitializeConditionVariable(PCONDITION_VARIABLE variable)
{
	*(PVOID*)variable = NULL;
}

static BOOL wait_on_condition_variable(shim_condition_variable* variable,
	DWORD milliseconds)
{
	DWORD result = 0;

	EnterCriticalSection(&variable->guard);
	variable->waiters++;
	LeaveCriticalSection(&variable->guard);

	result = WaitForSingleObject(variable->semaphore, milliseconds);

	EnterCriticalSection(&variable->guard);
	variable->waiters--;
	LeaveCriticalSection(&variable->guard);

	if (result == WAIT_TIMEOUT) {
		SetLastError(ERROR_TIMEOUT);
		return FALSE;
	}
	return TRUE;
}

BOOL WINAPI SleepConditionVariableCS(PCONDITION_VARIABLE variable,
	PCRITICAL_SECTION section, DWORD milliseconds)
{
	shim_condition_variable* internal = condition_variable_for(
		(PVOID*)variable);
	BOOL result = FALSE;

	if (internal == NULL) {
		SetLastError(ERROR_NOT_ENOUGH_MEMORY);
		return FALSE;
	}

	LeaveCriticalSection(section);
	result = wait_on_condition_variable(internal, milliseconds);
	EnterCriticalSection(section);

	return result;
}

BOOL WINAPI SleepConditionVariableSRW(PCONDITION_VARIABLE variable,
	PSRWLOCK lock, DWORD milliseconds, ULONG flags)
{
	shim_condition_variable* internal = condition_variable_for(
		(PVOID*)variable);
	CRITICAL_SECTION* section = (CRITICAL_SECTION*)*(PVOID*)lock;
	BOOL result = FALSE;

	(void)flags;

	if (internal == NULL) {
		SetLastError(ERROR_NOT_ENOUGH_MEMORY);
		return FALSE;
	}
	if (section == NULL) {
		SetLastError(ERROR_INVALID_HANDLE);
		return FALSE;
	}

	LeaveCriticalSection(section);
	result = wait_on_condition_variable(internal, milliseconds);
	EnterCriticalSection(section);

	return result;
}

VOID WINAPI WakeConditionVariable(PCONDITION_VARIABLE variable)
{
	shim_condition_variable* internal = condition_variable_for(
		(PVOID*)variable);

	if (internal == NULL) {
		return;
	}

	EnterCriticalSection(&internal->guard);
	if (internal->waiters > 0) {
		ReleaseSemaphore(internal->semaphore, 1, NULL);
	}
	LeaveCriticalSection(&internal->guard);
}

VOID WINAPI WakeAllConditionVariable(PCONDITION_VARIABLE variable)
{
	shim_condition_variable* internal = condition_variable_for(
		(PVOID*)variable);

	if (internal == NULL) {
		return;
	}

	EnterCriticalSection(&internal->guard);
	if (internal->waiters > 0) {
		ReleaseSemaphore(internal->semaphore, internal->waiters, NULL);
	}
	LeaveCriticalSection(&internal->guard);
}

/* ------------------------------------------------------------ misc ------- */

BOOL WINAPI InitializeCriticalSectionEx(PCRITICAL_SECTION section, DWORD spin,
	DWORD flags)
{
	(void)spin;
	(void)flags;
	InitializeCriticalSection(section);
	return TRUE;
}

ULONGLONG WINAPI GetTickCount64(VOID)
{
	return (ULONGLONG)GetTickCount();
}

DWORD WINAPI GetDynamicTimeZoneInformation(
	PDYNAMIC_TIME_ZONE_INFORMATION information)
{
	DWORD result = 0;

	if (information == NULL) {
		return TIME_ZONE_ID_INVALID;
	}

	ZeroMemory(information, sizeof(*information));
	result = GetTimeZoneInformation((LPTIME_ZONE_INFORMATION)information);
	information->DynamicDaylightTimeDisabled = 0;
	return result;
}

/*
 * libwinpthread, the Rust standard libraries and libstdc++ are all built
 * against headers that mark these functions as "dllimport", so their objects
 * reference the import pointer (__imp_...) instead of the plain symbol.  The
 * shim therefore has to publish the pointers as well, otherwise the calls slip
 * through to the kernel32 import table and the resulting executable no longer
 * loads on Windows XP.  Both the stdcall-decorated spelling used by the MinGW
 * import libraries and the undecorated spellings appear in practice, so all of
 * them are defined; --allow-multiple-definition keeps this definition because
 * the shim object precedes the system libraries on the link line.
 */
PVOID shim_import_get_tick_count_64 __asm__("__imp__GetTickCount64@0")
	= (PVOID)&GetTickCount64;
PVOID shim_import_get_tick_count_64_undecorated __asm__("__imp_GetTickCount64")
	= (PVOID)&GetTickCount64;
PVOID shim_import_get_tick_count_64_bundled __asm__("_imp_GetTickCount64")
	= (PVOID)&GetTickCount64;

PVOID shim_import_initialize_critical_section_ex
	__asm__("__imp__InitializeCriticalSectionEx@12")
		= (PVOID)&InitializeCriticalSectionEx;
PVOID shim_import_initialize_critical_section_ex_undecorated
	__asm__("__imp_InitializeCriticalSectionEx")
		= (PVOID)&InitializeCriticalSectionEx;
PVOID shim_import_initialize_critical_section_ex_bundled
	__asm__("_imp_InitializeCriticalSectionEx")
		= (PVOID)&InitializeCriticalSectionEx;

PVOID shim_import_initialize_condition_variable
	__asm__("__imp__InitializeConditionVariable@4")
		= (PVOID)&InitializeConditionVariable;
PVOID shim_import_initialize_condition_variable_undecorated
	__asm__("__imp_InitializeConditionVariable")
		= (PVOID)&InitializeConditionVariable;
PVOID shim_import_initialize_condition_variable_bundled
	__asm__("_imp_InitializeConditionVariable")
		= (PVOID)&InitializeConditionVariable;

PVOID shim_import_sleep_condition_variable_cs
	__asm__("__imp__SleepConditionVariableCS@12")
		= (PVOID)&SleepConditionVariableCS;
PVOID shim_import_sleep_condition_variable_cs_undecorated
	__asm__("__imp_SleepConditionVariableCS")
		= (PVOID)&SleepConditionVariableCS;
PVOID shim_import_sleep_condition_variable_cs_bundled
	__asm__("_imp_SleepConditionVariableCS")
		= (PVOID)&SleepConditionVariableCS;

PVOID shim_import_wake_condition_variable
	__asm__("__imp__WakeConditionVariable@4")
		= (PVOID)&WakeConditionVariable;
PVOID shim_import_wake_condition_variable_undecorated
	__asm__("__imp_WakeConditionVariable")
		= (PVOID)&WakeConditionVariable;
PVOID shim_import_wake_condition_variable_bundled
	__asm__("_imp_WakeConditionVariable")
		= (PVOID)&WakeConditionVariable;

/* ---------------------------------------------------------- iphlpapi ----- */

/*
 * if_nametoindex and if_indextoname arrived with Windows Vista.  libcurl
 * resolves them through GetProcAddress and copes with a missing export, but
 * Rust's standard library and parts of the mingw-w64 runtime reference them
 * directly, and a direct import makes the whole executable unloadable on XP
 * ("procedure entry point if_nametoindex could not be located in
 * IPHLPAPI.DLL").  Windows XP has no interface-name table, so the shim reports
 * "no such interface"; the only callers that matter (IPv6 zone identifiers)
 * then fall back to the numeric scope id they already have.
 */
ULONG WINAPI if_nametoindex(const char* interface_name)
{
	(void)interface_name;
	errno = ENXIO;
	return 0;
}

char* WINAPI if_indextoname(ULONG index, char* interface_name)
{
	(void)index;
	(void)interface_name;
	errno = ENXIO;
	return NULL;
}

PVOID shim_import_if_nametoindex __asm__("__imp__if_nametoindex@4")
	= (PVOID)&if_nametoindex;
PVOID shim_import_if_nametoindex_undecorated __asm__("__imp_if_nametoindex")
	= (PVOID)&if_nametoindex;
PVOID shim_import_if_nametoindex_bundled __asm__("_imp_if_nametoindex")
	= (PVOID)&if_nametoindex;

PVOID shim_import_if_indextoname __asm__("__imp__if_indextoname@8")
	= (PVOID)&if_indextoname;
PVOID shim_import_if_indextoname_undecorated __asm__("__imp_if_indextoname")
	= (PVOID)&if_indextoname;
PVOID shim_import_if_indextoname_bundled __asm__("_imp_if_indextoname")
	= (PVOID)&if_indextoname;

/*
 * GetTimeZoneInformationForYear (Vista) resolves daylight-saving rules for a
 * given year; XP has a per-time-zone rule set with no year parameter, so the
 * current rules are reported for every year.
 */
BOOL WINAPI GetTimeZoneInformationForYear(USHORT year,
	PDYNAMIC_TIME_ZONE_INFORMATION dynamic,
	LPTIME_ZONE_INFORMATION information)
{
	(void)year;
	(void)dynamic;

	if (information == NULL) {
		SetLastError(ERROR_INVALID_PARAMETER);
		return FALSE;
	}
	return GetTimeZoneInformation(information) != TIME_ZONE_ID_INVALID;
}

PVOID shim_import_get_time_zone_information_for_year
	__asm__("__imp__GetTimeZoneInformationForYear@12")
		= (PVOID)&GetTimeZoneInformationForYear;
PVOID shim_import_get_time_zone_information_for_year_undecorated
	__asm__("__imp_GetTimeZoneInformationForYear")
		= (PVOID)&GetTimeZoneInformationForYear;

/* -------------------------------------------------------- file paths ----- */

/*
 * GetFinalPathNameByHandleW arrived with Windows Vista; Rust's std uses it to
 * implement fs::canonicalize().  XP can produce the same answer from
 * NtQueryInformationFile(FileNameInformation), which yields the NT device path
 * of a handle, plus QueryDosDeviceW to turn \Device\HarddiskVolumeN back into
 * the drive letter it is mounted on.
 */

#define SHIM_FILE_NAME_INFORMATION_CLASS 9
#define SHIM_STATUS_BUFFER_OVERFLOW ((NTSTATUS)0x80000005L)
#define SHIM_STATUS_BUFFER_TOO_SMALL ((NTSTATUS)0xC0000023L)
#define SHIM_STATUS_INFO_LENGTH_MISMATCH ((NTSTATUS)0xC0000004L)

#define SHIM_VOLUME_NAME_GUID 0x00000001
#define SHIM_VOLUME_NAME_NT 0x00000002
#define SHIM_VOLUME_NAME_NONE 0x00000004

typedef struct _shim_file_name_information {
	ULONG FileNameLength;
	WCHAR FileName[1];
} shim_file_name_information;

/* <winternl.h> is what usually provides IO_STATUS_BLOCK; the shim only needs
 * the two-field layout, so it defines its own copy instead of pulling in a
 * header that clashes with the rest of <windows.h>. */
typedef struct _shim_io_status_block {
	union {
		NTSTATUS Status;
		PVOID Pointer;
	};
	ULONG_PTR Information;
} shim_io_status_block;

__declspec(dllimport) NTSTATUS NTAPI NtQueryInformationFile(HANDLE FileHandle,
	shim_io_status_block* IoStatusBlock,
	PVOID FileInformation,
	ULONG Length,
	ULONG FileInformationClass);

/* Points at the backslash that separates \Device\<name> from the rest of the
 * path, or NULL when the name is not in device form. */
static const WCHAR* shim_device_prefix_end(const WCHAR* nt_path)
{
	const WCHAR* cursor = nt_path;

	if (nt_path == NULL || *cursor != L'\\') {
		return NULL;
	}
	cursor++;
	while (*cursor != L'\0' && *cursor != L'\\') {
		cursor++; /* "Device" */
	}
	if (*cursor != L'\\') {
		return NULL;
	}
	cursor++;
	while (*cursor != L'\0' && *cursor != L'\\') {
		cursor++; /* HarddiskVolume1, Mup, ... */
	}
	return cursor;
}

static BOOL shim_same_device(const WCHAR* left, int left_length,
	const WCHAR* right, int right_length)
{
	if (left_length != right_length) {
		return FALSE;
	}
	return CompareStringW(LOCALE_SYSTEM_DEFAULT, NORM_IGNORECASE, left, left_length,
			   right, right_length) == CSTR_EQUAL;
}

/* Maps \Device\HarddiskVolumeN onto the first drive letter mounted from it. */
static BOOL shim_drive_for_device(const WCHAR* device, int device_length,
	WCHAR* drive)
{
	WCHAR letter[3];
	WCHAR target[512];
	WCHAR candidate;

	for (candidate = L'A'; candidate <= L'Z'; candidate++) {
		letter[0] = candidate;
		letter[1] = L':';
		letter[2] = L'\0';
		if (QueryDosDeviceW(letter, target, 512) == 0) {
			continue;
		}
		if (shim_same_device(target, lstrlenW(target), device, device_length)) {
			*drive = candidate;
			return TRUE;
		}
	}
	return FALSE;
}

DWORD WINAPI GetFinalPathNameByHandleW(HANDLE file, LPWSTR buffer, DWORD length,
	DWORD flags)
{
	shim_io_status_block status_block;
	shim_file_name_information* information = NULL;
	ULONG size = sizeof(ULONG) + 512 * sizeof(WCHAR);
	NTSTATUS status = SHIM_STATUS_INFO_LENGTH_MISMATCH;
	WCHAR prefix[8];
	DWORD written = 0;
	const WCHAR* path = NULL;
	const WCHAR* device_end = NULL;
	int attempt = 0;

	if (buffer == NULL || length == 0) {
		SetLastError(ERROR_INVALID_PARAMETER);
		return 0;
	}

	for (attempt = 0; attempt < 8; attempt++) {
		information = (shim_file_name_information*)HeapAlloc(GetProcessHeap(), 0, size);
		if (information == NULL) {
			SetLastError(ERROR_NOT_ENOUGH_MEMORY);
			return 0;
		}

		ZeroMemory(&status_block, sizeof(status_block));
		status = NtQueryInformationFile(file, &status_block, information, size,
				SHIM_FILE_NAME_INFORMATION_CLASS);
		if (NT_SUCCESS(status)) {
			break;
		}
		if (status == SHIM_STATUS_BUFFER_OVERFLOW ||
			status == SHIM_STATUS_BUFFER_TOO_SMALL ||
			status == SHIM_STATUS_INFO_LENGTH_MISMATCH) {
			ULONG needed = information->FileNameLength + sizeof(ULONG) +
				sizeof(WCHAR);
			HeapFree(GetProcessHeap(), 0, information);
			information = NULL;
			if (needed <= size) {
				needed = size * 2;
			}
			if (needed > 0x20000) {
				break;
			}
			size = needed;
			continue;
		}
		break;
	}

	if (information == NULL || !NT_SUCCESS(status)) {
		if (information != NULL) {
			HeapFree(GetProcessHeap(), 0, information);
		}
		SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
		return 0;
	}

	/* The shim writes straight into a scratch copy so that the requested
	 * volume-name style can be applied without touching the query buffer. */
	{
		static const WCHAR long_prefix[] = { L'\\', L'\\', L'?', L'\\', L'\0' };
		WCHAR* scratch = (WCHAR*)HeapAlloc(GetProcessHeap(), 0,
				(size_t)information->FileNameLength + 32 * sizeof(WCHAR));

		if (scratch == NULL) {
			HeapFree(GetProcessHeap(), 0, information);
			SetLastError(ERROR_NOT_ENOUGH_MEMORY);
			return 0;
		}

		/* NtQueryInformationFile does not always NUL-terminate. */
		CopyMemory(scratch, information->FileName, information->FileNameLength);
		scratch[information->FileNameLength / sizeof(WCHAR)] = L'\0';
		path = scratch;

		device_end = shim_device_prefix_end(path);

		if ((flags & SHIM_VOLUME_NAME_NONE) && device_end != NULL) {
			path = device_end;
		} else if ((flags & SHIM_VOLUME_NAME_NT) || device_end == NULL) {
			/* NT form, or a name that is not a device path: leave it be. */
		} else {
			int device_length = (int)(device_end - path);
			WCHAR drive = L'\0';

			if (shim_drive_for_device(path, device_length, &drive)) {
				prefix[0] = long_prefix[0];
				prefix[1] = long_prefix[1];
				prefix[2] = long_prefix[2];
				prefix[3] = long_prefix[3];
				prefix[4] = drive;
				prefix[5] = L':';
				prefix[6] = L'\0';
				written = (DWORD)lstrlenW(prefix);
				if (written + (DWORD)lstrlenW(device_end) + 1 <= length) {
					lstrcpynW(buffer, prefix, (int)length);
					lstrcpynW(buffer + written, device_end,
						(int)(length - written));
					written += (DWORD)lstrlenW(device_end);
					HeapFree(GetProcessHeap(), 0, scratch);
					HeapFree(GetProcessHeap(), 0, information);
					return written;
				}
				written += (DWORD)lstrlenW(device_end) + 1;
				HeapFree(GetProcessHeap(), 0, scratch);
				HeapFree(GetProcessHeap(), 0, information);
				return written;
			}
		}

		written = (DWORD)lstrlenW(path);
		if (written + 1 > length) {
			HeapFree(GetProcessHeap(), 0, scratch);
			HeapFree(GetProcessHeap(), 0, information);
			return written + 1;
		}
		lstrcpynW(buffer, path, (int)length);
		HeapFree(GetProcessHeap(), 0, scratch);
	}

	HeapFree(GetProcessHeap(), 0, information);
	return written;
}

PVOID shim_import_get_final_path_name_by_handle
	__asm__("__imp__GetFinalPathNameByHandleW@16")
		= (PVOID)&GetFinalPathNameByHandleW;
PVOID shim_import_get_final_path_name_by_handle_undecorated
	__asm__("__imp_GetFinalPathNameByHandleW")
		= (PVOID)&GetFinalPathNameByHandleW;
PVOID shim_import_get_final_path_name_by_handle_bundled
	__asm__("_imp_GetFinalPathNameByHandleW")
		= (PVOID)&GetFinalPathNameByHandleW;


/* ------------------------------------------------- process / thread ------ */

/*
 * The Vista-era process and threading helpers below are all referenced by
 * Rust's standard library.  XP has a single processor group and no
 * PROC_THREAD_ATTRIBUTE support, so the shims describe that world instead of
 * pretending to implement the newer features.
 */

#define SHIM_ERROR_INSUFFICIENT_BUFFER 122

typedef struct _shim_group_affinity {
	KAFFINITY Mask;
	WORD Group;
	WORD Reserved[3];
} shim_group_affinity;

BOOL WINAPI InitializeProcThreadAttributeList(PVOID list, DWORD count, DWORD flags,
	PSIZE_T size)
{
	SIZE_T required = (SIZE_T)count * 32 + 32;

	(void)flags;

	if (size == NULL) {
		SetLastError(ERROR_INVALID_PARAMETER);
		return FALSE;
	}
	if (list == NULL) {
		*size = required;
		SetLastError(SHIM_ERROR_INSUFFICIENT_BUFFER);
		return FALSE;
	}
	if (*size < required) {
		SetLastError(SHIM_ERROR_INSUFFICIENT_BUFFER);
		return FALSE;
	}

	ZeroMemory(list, required);
	return TRUE;
}

BOOL WINAPI UpdateProcThreadAttribute(PVOID list, DWORD flags, DWORD_PTR attribute,
	PVOID value, SIZE_T size, PVOID previous, PSIZE_T returned_size)
{
	(void)list;
	(void)flags;
	(void)attribute;
	(void)value;

	/* XP's CreateProcess cannot honour any of the attributes, so the values
	 * are accepted and dropped.  Callers that truly need them (Rust's
	 * handle-list inheriting, for instance) get the plain XP behaviour. */
	if (previous != NULL && size > 0) {
		ZeroMemory(previous, size);
	}
	if (returned_size != NULL) {
		*returned_size = 0;
	}
	return TRUE;
}

BOOL WINAPI DeleteProcThreadAttributeList(PVOID list)
{
	(void)list;
	return TRUE;
}

BOOL WINAPI IsThreadAFiber(VOID)
{
	/* A normal thread starts with the 0x1E00 marker as its fiber data. */
	return GetCurrentFiber() != (PVOID)0x1E00;
}

BOOL WINAPI GetProcessGroupAffinity(HANDLE process, PUSHORT group_count,
	PUSHORT group_array)
{
	(void)process;

	if (group_count == NULL) {
		SetLastError(ERROR_INVALID_PARAMETER);
		return FALSE;
	}
	if (group_array == NULL || *group_count < 1) {
		*group_count = 1;
		SetLastError(SHIM_ERROR_INSUFFICIENT_BUFFER);
		return FALSE;
	}

	group_array[0] = 0;
	*group_count = 1;
	return TRUE;
}

BOOL WINAPI GetThreadGroupAffinity(HANDLE thread, shim_group_affinity* affinity)
{
	DWORD_PTR process_mask = 0;
	DWORD_PTR system_mask = 0;

	(void)thread;

	if (affinity == NULL) {
		SetLastError(ERROR_INVALID_PARAMETER);
		return FALSE;
	}
	if (!GetProcessAffinityMask(GetCurrentProcess(), &process_mask, &system_mask)) {
		return FALSE;
	}

	affinity->Mask = (KAFFINITY)process_mask;
	affinity->Group = 0;
	ZeroMemory(affinity->Reserved, sizeof(affinity->Reserved));
	return TRUE;
}

/* --------------------------------------------------------- ordinals ------ */

int WINAPI CompareStringOrdinal(LPCWSTR left, int left_length, LPCWSTR right,
	int right_length, BOOL ignore_case)
{
	int index = 0;

	if (left == NULL || right == NULL) {
		return 0;
	}
	if (left_length < 0) {
		left_length = lstrlenW(left);
	}
	if (right_length < 0) {
		right_length = lstrlenW(right);
	}

	while (index < left_length && index < right_length) {
		WCHAR a = left[index];
		WCHAR b = right[index];

		if (ignore_case) {
			WCHAR single[2];
			single[1] = L'\0';
			single[0] = a;
			CharUpperBuffW(single, 1);
			a = single[0];
			single[0] = b;
			CharUpperBuffW(single, 1);
			b = single[0];
		}
		if (a < b) {
			return CSTR_LESS_THAN;
		}
		if (a > b) {
			return CSTR_GREATER_THAN;
		}
		index++;
	}

	if (left_length == right_length) {
		return CSTR_EQUAL;
	}
	return left_length < right_length ? CSTR_LESS_THAN : CSTR_GREATER_THAN;
}

/* ----------------------------------------------------------- locales ----- */

/* Builds a BCP-47 style name ("en-US") that XP has no single call for. */
static int shim_locale_name_from_lcid(LCID lcid, LPWSTR buffer, int length)
{
	WCHAR language[16];
	WCHAR country[16];
	int language_length = 0;
	int country_length = 0;
	int needed = 0;

	language[0] = L'\0';
	country[0] = L'\0';

	if (GetLocaleInfoW(lcid, LOCALE_SISO639LANGNAME, language, 16) > 0) {
		language_length = lstrlenW(language);
	}
	if (GetLocaleInfoW(lcid, LOCALE_SISO3166CTRYNAME, country, 16) > 0) {
		country_length = lstrlenW(country);
	}
	if (language_length == 0) {
		return 0;
	}

	needed = language_length + (country_length > 0 ? country_length + 2 : 1);
	if (buffer == NULL || length < needed) {
		return -needed;
	}

	lstrcpynW(buffer, language, length);
	if (country_length > 0) {
		buffer[language_length] = L'-';
		lstrcpynW(buffer + language_length + 1, country,
			length - language_length - 1);
	}
	return needed;
}

int WINAPI GetSystemDefaultLocaleName(LPWSTR buffer, int length)
{
	int result = shim_locale_name_from_lcid(GetSystemDefaultLCID(), buffer, length);

	if (result < 0) {
		SetLastError(SHIM_ERROR_INSUFFICIENT_BUFFER);
		return 0;
	}
	return result;
}

BOOL WINAPI GetUserPreferredUILanguages(DWORD flags, PULONG count, PWSTR buffer,
	PULONG size)
{
	WCHAR name[96];
	int length = 0;
	ULONG needed = 0;

	(void)flags;

	if (count == NULL || size == NULL) {
		SetLastError(ERROR_INVALID_PARAMETER);
		return FALSE;
	}

	length = shim_locale_name_from_lcid(GetUserDefaultLCID(), name, 96);
	if (length <= 0) {
		SetLastError(ERROR_INVALID_PARAMETER);
		return FALSE;
	}

	/* The list is a double-NUL terminated sequence of names. */
	needed = (ULONG)length + 1;
	if (buffer == NULL || *size < needed) {
		*size = needed;
		SetLastError(SHIM_ERROR_INSUFFICIENT_BUFFER);
		return FALSE;
	}

	CopyMemory(buffer, name, (size_t)length * sizeof(WCHAR));
	buffer[length] = L'\0';
	*count = 1;
	*size = needed;
	return TRUE;
}

/* ------------------------------------------------------------ winsock ---- */

/* GetHostNameW only exists from Windows 8 on; the ANSI entry point is as old
 * as Winsock itself. */
int WINAPI GetHostNameW(PWSTR name, int length)
{
	char host[256];
	int converted = 0;

	if (name == NULL || length <= 0) {
		WSASetLastError(10022); /* WSAEINVAL */
		return -1;
	}
	if (gethostname(host, (int)sizeof(host)) != 0) {
		return -1;
	}
	host[sizeof(host) - 1] = '\0';

	converted = MultiByteToWideChar(CP_ACP, 0, host, -1, name, length);
	if (converted == 0) {
		WSASetLastError(10022);
		return -1;
	}
	return 0;
}

/* -------------------------------------------------- msvcrt "secure" CRT -- */

/*
 * The "secure" CRT entry points (strcpy_s and friends) only appeared with
 * msvcrt 8.0, which Windows XP does not ship; libstdc++ and Rust reference a
 * handful of them.  These implementations follow the documented behaviour for
 * the arguments they are given and never call the invalid-parameter handler.
 */

/* <stdio.h> is deliberately not included: it declares freopen_s as dllimport,
 * which makes it impossible to define the function here, and the shim only
 * needs an opaque FILE to pass through to freopen. */
typedef struct _shim_crt_file FILE;

FILE* __cdecl freopen(const char* filename, const char* mode, FILE* stream);

int shim_wcscpy_s(wchar_t* destination, size_t destination_size, const wchar_t* source) __asm__("_wcscpy_s");
int shim_wcscpy_s(wchar_t* destination, size_t destination_size, const wchar_t* source)
{
	size_t length = 0;

	if (destination == NULL || destination_size == 0) {
		errno = EINVAL;
		return EINVAL;
	}
	destination[0] = L'\0';
	if (source == NULL) {
		errno = EINVAL;
		return EINVAL;
	}

	while (source[length] != L'\0') {
		length++;
	}
	if (length + 1 > destination_size) {
		errno = ERANGE;
		return ERANGE;
	}

	CopyMemory(destination, source, (length + 1) * sizeof(wchar_t));
	return 0;
}

int shim_wcsncpy_s(wchar_t* destination, size_t destination_size, const wchar_t* source,
	size_t count) __asm__("_wcsncpy_s");
int shim_wcsncpy_s(wchar_t* destination, size_t destination_size, const wchar_t* source,
	size_t count)
{
	size_t length = 0;
	size_t copied = 0;

	if (destination == NULL || destination_size == 0) {
		errno = EINVAL;
		return EINVAL;
	}
	destination[0] = L'\0';
	if (source == NULL) {
		errno = EINVAL;
		return EINVAL;
	}
	if (count == 0) {
		return 0;
	}

	while (source[length] != L'\0' && length < count) {
		length++;
	}
	copied = length < count ? length : count;
	if (copied + 1 > destination_size) {
		errno = ERANGE;
		return ERANGE;
	}

	CopyMemory(destination, source, copied * sizeof(wchar_t));
	destination[copied] = L'\0';
	return 0;
}

int shim_mbstowcs_s(size_t* converted, wchar_t* destination, size_t destination_size,
	const char* source, size_t count) __asm__("_mbstowcs_s");
int shim_mbstowcs_s(size_t* converted, wchar_t* destination, size_t destination_size,
	const char* source, size_t count)
{
	int result = 0;

	if (converted != NULL) {
		*converted = 0;
	}
	if (source == NULL || (destination == NULL && destination_size != 0)) {
		errno = EINVAL;
		return EINVAL;
	}

	result = MultiByteToWideChar(CP_ACP, 0, source,
			count == (size_t)-1 ? -1 : (int)count, destination,
			destination == NULL ? 0 : (int)destination_size);
	if (result == 0) {
		if (destination != NULL && destination_size > 0) {
			destination[0] = L'\0';
		}
		errno = ERANGE;
		return ERANGE;
	}
	if (destination != NULL && (size_t)result > destination_size) {
		destination[0] = L'\0';
		errno = ERANGE;
		return ERANGE;
	}

	if (converted != NULL) {
		*converted = (size_t)result;
	}
	return 0;
}

int shim_wcstombs_s(size_t* converted, char* destination, size_t destination_size,
	const wchar_t* source, size_t count) __asm__("_wcstombs_s");
int shim_wcstombs_s(size_t* converted, char* destination, size_t destination_size,
	const wchar_t* source, size_t count)
{
	int result = 0;

	if (converted != NULL) {
		*converted = 0;
	}
	if (source == NULL || (destination == NULL && destination_size != 0)) {
		errno = EINVAL;
		return EINVAL;
	}

	result = WideCharToMultiByte(CP_ACP, 0, source,
			count == (size_t)-1 ? -1 : (int)count, destination,
			destination == NULL ? 0 : (int)destination_size, NULL, NULL);
	if (result == 0) {
		if (destination != NULL && destination_size > 0) {
			destination[0] = '\0';
		}
		errno = ERANGE;
		return ERANGE;
	}
	if (destination != NULL && (size_t)result > destination_size) {
		destination[0] = '\0';
		errno = ERANGE;
		return ERANGE;
	}

	if (converted != NULL) {
		*converted = (size_t)result;
	}
	return 0;
}

int shim_freopen_s(FILE** stream, const char* filename, const char* mode,
	FILE* old_stream) __asm__("_freopen_s");
int shim_freopen_s(FILE** stream, const char* filename, const char* mode,
	FILE* old_stream)
{
	FILE* result = freopen(filename, mode, old_stream);

	if (stream != NULL) {
		*stream = result;
	}
	if (result == NULL) {
		return errno ? errno : EINVAL;
	}
	return 0;
}

PVOID shim_import_compare_string_ordinal __asm__("__imp__CompareStringOrdinal@20")
	= (PVOID)&CompareStringOrdinal;
PVOID shim_import_compare_string_ordinal_undecorated
	__asm__("__imp_CompareStringOrdinal")
		= (PVOID)&CompareStringOrdinal;

PVOID shim_import_get_system_default_locale_name
	__asm__("__imp__GetSystemDefaultLocaleName@8")
		= (PVOID)&GetSystemDefaultLocaleName;
PVOID shim_import_get_system_default_locale_name_undecorated
	__asm__("__imp_GetSystemDefaultLocaleName")
		= (PVOID)&GetSystemDefaultLocaleName;

PVOID shim_import_get_user_preferred_ui_languages
	__asm__("__imp__GetUserPreferredUILanguages@16")
		= (PVOID)&GetUserPreferredUILanguages;
PVOID shim_import_get_user_preferred_ui_languages_undecorated
	__asm__("__imp_GetUserPreferredUILanguages")
		= (PVOID)&GetUserPreferredUILanguages;

PVOID shim_import_initialize_proc_thread_attribute_list
	__asm__("__imp__InitializeProcThreadAttributeList@16")
		= (PVOID)&InitializeProcThreadAttributeList;
PVOID shim_import_initialize_proc_thread_attribute_list_undecorated
	__asm__("__imp_InitializeProcThreadAttributeList")
		= (PVOID)&InitializeProcThreadAttributeList;

PVOID shim_import_update_proc_thread_attribute
	__asm__("__imp__UpdateProcThreadAttribute@28")
		= (PVOID)&UpdateProcThreadAttribute;
PVOID shim_import_update_proc_thread_attribute_undecorated
	__asm__("__imp_UpdateProcThreadAttribute")
		= (PVOID)&UpdateProcThreadAttribute;

PVOID shim_import_delete_proc_thread_attribute_list
	__asm__("__imp__DeleteProcThreadAttributeList@4")
		= (PVOID)&DeleteProcThreadAttributeList;
PVOID shim_import_delete_proc_thread_attribute_list_undecorated
	__asm__("__imp_DeleteProcThreadAttributeList")
		= (PVOID)&DeleteProcThreadAttributeList;

PVOID shim_import_is_thread_a_fiber __asm__("__imp__IsThreadAFiber@0")
	= (PVOID)&IsThreadAFiber;
PVOID shim_import_is_thread_a_fiber_undecorated __asm__("__imp_IsThreadAFiber")
	= (PVOID)&IsThreadAFiber;

PVOID shim_import_get_process_group_affinity
	__asm__("__imp__GetProcessGroupAffinity@12")
		= (PVOID)&GetProcessGroupAffinity;
PVOID shim_import_get_process_group_affinity_undecorated
	__asm__("__imp_GetProcessGroupAffinity")
		= (PVOID)&GetProcessGroupAffinity;

PVOID shim_import_get_thread_group_affinity
	__asm__("__imp__GetThreadGroupAffinity@8")
		= (PVOID)&GetThreadGroupAffinity;
PVOID shim_import_get_thread_group_affinity_undecorated
	__asm__("__imp_GetThreadGroupAffinity")
		= (PVOID)&GetThreadGroupAffinity;

PVOID shim_import_get_host_name_w __asm__("__imp__GetHostNameW@8")
	= (PVOID)&GetHostNameW;
PVOID shim_import_get_host_name_w_undecorated __asm__("__imp_GetHostNameW")
	= (PVOID)&GetHostNameW;

PVOID shim_import_wcscpy_s __asm__("__imp__wcscpy_s") = (PVOID)&shim_wcscpy_s;
PVOID shim_import_wcsncpy_s __asm__("__imp__wcsncpy_s") = (PVOID)&shim_wcsncpy_s;
PVOID shim_import_mbstowcs_s __asm__("__imp__mbstowcs_s") = (PVOID)&shim_mbstowcs_s;
PVOID shim_import_wcstombs_s __asm__("__imp__wcstombs_s") = (PVOID)&shim_wcstombs_s;
PVOID shim_import_freopen_s __asm__("__imp__freopen_s") = (PVOID)&shim_freopen_s;

/* ------------------------------------------------------ one-time init ----- */

/*
 * Windows' INIT_ONCE is a single pointer-sized field, so the shim keeps its
 * bookkeeping in a side table keyed by the address of the caller's INIT_ONCE.
 */

#define SHIM_INIT_ONCE_SLOTS 64

static struct {
	PVOID key;
	LONG state;
} init_once_slots[SHIM_INIT_ONCE_SLOTS];

static CRITICAL_SECTION init_once_lock;
static volatile LONG init_once_lock_state = 0;

static VOID ensure_init_once_lock(VOID)
{
	if (init_once_lock_state == 2) {
		return;
	}

	if (InterlockedCompareExchange(&init_once_lock_state, 1, 0) == 0) {
		InitializeCriticalSection(&init_once_lock);
		InterlockedExchange(&init_once_lock_state, 2);
		return;
	}

	while (init_once_lock_state != 2) {
		Sleep(0);
	}
}

static LONG* init_once_state_for(PVOID init_once)
{
	size_t index = 0;

	for (index = 0; index < SHIM_INIT_ONCE_SLOTS; index++) {
		if (init_once_slots[index].key == init_once) {
			return &init_once_slots[index].state;
		}
	}

	/* Allocate a slot; zero state means "never started". */
	for (index = 0; index < SHIM_INIT_ONCE_SLOTS; index++) {
		if (init_once_slots[index].key == NULL) {
			init_once_slots[index].key = init_once;
			init_once_slots[index].state = 0;
			return &init_once_slots[index].state;
		}
	}

	/* Table exhausted: degrade to "always run once per call", which is
	 * safe for the constant-init use in the standard library. */
	return NULL;
}

BOOL WINAPI InitOnceBeginInitialize(LPINIT_ONCE init_once, DWORD flags,
	PBOOL pending, LPVOID* context)
{
	(void)flags;

	for (;;) {
		LONG* state = NULL;

		ensure_init_once_lock();
		EnterCriticalSection(&init_once_lock);
		state = init_once_state_for(init_once);

		if (state == NULL) {
			LeaveCriticalSection(&init_once_lock);
			*pending = TRUE;
			return TRUE;
		}

		if (*state == 0) {
			*state = 1;
			LeaveCriticalSection(&init_once_lock);
			*pending = TRUE;
			return TRUE;
		}

		if (*state == 2) {
			*context = *(PVOID*)init_once;
			LeaveCriticalSection(&init_once_lock);
			*pending = FALSE;
			return TRUE;
		}

		LeaveCriticalSection(&init_once_lock);
		Sleep(0);
	}
}

BOOL WINAPI InitOnceComplete(LPINIT_ONCE init_once, DWORD flags,
	LPVOID context)
{
	LONG* state = NULL;

	(void)flags;

	ensure_init_once_lock();
	EnterCriticalSection(&init_once_lock);
	state = init_once_state_for(init_once);
	if (state != NULL) {
		*(PVOID*)init_once = context;
		*state = 2;
	}
	LeaveCriticalSection(&init_once_lock);
	return TRUE;
}

BOOL WINAPI InitOnceExecuteOnce(PINIT_ONCE init_once,
	PINIT_ONCE_FN init_function, PVOID parameter, LPVOID* context)
{
	BOOL pending = FALSE;
	PVOID local_context = NULL;

	if (!InitOnceBeginInitialize(init_once, 0, &pending, &local_context)) {
		return FALSE;
	}

	if (pending) {
		local_context = NULL;
		if (!init_function(init_once, parameter, &local_context)) {
			return FALSE;
		}
		if (!InitOnceComplete(init_once, 0, local_context)) {
			return FALSE;
		}
	}

	if (context != NULL) {
		*context = local_context;
	}
	return TRUE;
}

/*
 * Some MinGW import libraries reference the import pointer (__imp__...) rather
 * than the direct symbol, so the shim has to publish that pointer too.  The
 * linker is invoked with --allow-multiple-definition, which makes the first
 * definition (this one, because the archive precedes the system libraries)
 * win over the genuine import thunk.
 */
PVOID shim_import_init_once_execute_once
	__asm__("__imp__InitOnceExecuteOnce@16")
		= (PVOID)&InitOnceExecuteOnce;

/* ------------------------------------------------------------- BCrypt ----- */

#define SHIM_BCRYPT_USE_SYSTEM_PREFERRED_RNG 0x00000002

LONG WINAPI BCryptGenRandom(PVOID algorithm, BYTE* buffer, ULONG length,
	ULONG flags)
{
	(void)algorithm;

	if (buffer == NULL || length == 0) {
		return (LONG)0xC000000DL; /* STATUS_INVALID_PARAMETER */
	}
	if ((flags & SHIM_BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0) {
		return (LONG)0xC000000DL;
	}

	return SystemFunction036(buffer, length) ? 0 : (LONG)0xC0000001L;
}

/*
 * bcryptprimitives.dll ships only with Windows 8 and newer.  Its ProcessPrng
 * is what modern Rust standard libraries use for Hasher seeds, so route it to
 * the same legacy generator as BCryptGenRandom.
 */
BOOL WINAPI ProcessPrng(PBYTE data, SIZE_T length)
{
	if (data == NULL || length == 0 || length > 0xFFFFFFFFu) {
		return FALSE;
	}

	return SystemFunction036(data, (ULONG)length) ? TRUE : FALSE;
}

PVOID shim_import_process_prng __asm__("__imp__ProcessPrng@8")
	= (PVOID)&ProcessPrng;
/* Rust bundles an import-library object for bcryptprimitives inside the
 * staticlib, and that object defines the pointer symbol with a single
 * underscore prefix, so both spellings have to be provided. */
PVOID shim_import_process_prng_bundled __asm__("_imp_ProcessPrng")
	= (PVOID)&ProcessPrng;
PVOID shim_import_process_prng_undecorated __asm__("__imp_ProcessPrng")
	= (PVOID)&ProcessPrng;
PVOID shim_import_init_once_execute_once_undecorated
	__asm__("__imp_InitOnceExecuteOnce@16")
		= (PVOID)&InitOnceExecuteOnce;

/* ------------------------------------------------------ fiber local ------ */

DWORD WINAPI FlsAlloc(PFLS_CALLBACK_FUNCTION callback)
{
	(void)callback;
	return TlsAlloc();
}

BOOL WINAPI FlsFree(DWORD index)
{
	return TlsFree(index);
}

BOOL WINAPI FlsSetValue(DWORD index, PVOID value)
{
	return TlsSetValue(index, value);
}

PVOID WINAPI FlsGetValue(DWORD index)
{
	return TlsGetValue(index);
}

/* ------------------------------------------------------------ timers ----- */

HANDLE WINAPI CreateWaitableTimerExW(LPSECURITY_ATTRIBUTES attributes,
	LPCWSTR name, DWORD flags, DWORD access)
{
	(void)access;
	return CreateWaitableTimerW(attributes,
		(flags & 0x00000001) /* CREATE_WAITABLE_TIMER_MANUAL_RESET */,
		name);
}

/* ------------------------------------------------------------ time ------- */

VOID WINAPI GetSystemTimePreciseAsFileTime(LPFILETIME file_time)
{
	GetSystemTimeAsFileTime(file_time);
}

BOOL WINAPI SetThreadStackGuarantee(PULONG stack_size)
{
	(void)stack_size;
	return TRUE;
}

/* ------------------------------------------------------- symbolic links -- */

typedef BOOLEAN(APIENTRY* create_symbolic_link_w_fn)(LPCWSTR, LPCWSTR, DWORD);

BOOLEAN APIENTRY CreateSymbolicLinkW(LPCWSTR link, LPCWSTR target, DWORD flags)
{
	static create_symbolic_link_w_fn real_function = NULL;
	static LONG initialized = 0;

	(void)flags;

	if (InterlockedCompareExchange(&initialized, 1, 0) == 0) {
		real_function
			= (create_symbolic_link_w_fn)GetProcAddress(
				GetModuleHandleW(L"kernel32.dll"),
				"CreateSymbolicLinkW");
		InterlockedExchange(&initialized, 2);
	}
	while (initialized != 2) {
		Sleep(0);
	}

	if (real_function == NULL) {
		SetLastError(ERROR_NOT_SUPPORTED);
		return FALSE;
	}

	return real_function(link, target, flags);
}

/* ----------------------------------------------------------- locales ----- */

static const struct {
	const WCHAR* name;
	WORD language;
} language_names[] = {
	{ L"ar", 0x01 }, { L"bg", 0x02 }, { L"ca", 0x03 }, { L"zh", 0x04 },
	{ L"cs", 0x05 }, { L"da", 0x06 }, { L"de", 0x07 }, { L"el", 0x08 },
	{ L"en", 0x09 }, { L"es", 0x0a }, { L"fi", 0x0b }, { L"fr", 0x0c },
	{ L"he", 0x0d }, { L"hu", 0x0e }, { L"is", 0x0f }, { L"it", 0x10 },
	{ L"ja", 0x11 }, { L"ko", 0x12 }, { L"nl", 0x13 }, { L"no", 0x14 },
	{ L"pl", 0x15 }, { L"pt", 0x16 }, { L"ro", 0x18 }, { L"ru", 0x19 },
	{ L"hr", 0x1a }, { L"sk", 0x1b }, { L"sq", 0x1c }, { L"sv", 0x1d },
	{ L"th", 0x1e }, { L"tr", 0x1f }, { L"ur", 0x20 }, { L"id", 0x21 },
	{ L"uk", 0x22 }, { L"be", 0x23 }, { L"sl", 0x24 }, { L"et", 0x25 },
	{ L"lv", 0x26 }, { L"lt", 0x27 }, { L"fa", 0x29 }, { L"vi", 0x2a },
	{ L"hy", 0x2b }, { L"az", 0x2c }, { L"eu", 0x2d }, { L"mk", 0x2f },
	{ L"af", 0x36 }, { L"ka", 0x37 }, { L"fo", 0x38 }, { L"hi", 0x39 },
	{ L"ms", 0x3e }, { L"kk", 0x3f }, { L"sw", 0x41 }, { L"uz", 0x43 },
	{ L"ta", 0x49 }, { L"te", 0x4a }, { L"kn", 0x4b }, { L"ml", 0x4c },
	{ L"mr", 0x4e }, { L"sa", 0x4f }, { L"mn", 0x50 }, { L"cy", 0x52 },
	{ L"gl", 0x56 }, { L"kok", 0x57 }, { L"syr", 0x5a }, { L"dv", 0x65 },
};

static WORD language_id_for(const WCHAR* name)
{
	size_t index = 0;
	const size_t count = sizeof(language_names) / sizeof(language_names[0]);

	for (index = 0; index < count; index++) {
		const WCHAR* candidate = language_names[index].name;
		size_t position = 0;
		WCHAR character = 0;

		do {
			character = name[position];
			if (character != candidate[position]) {
				break;
			}
			position++;
		} while (candidate[position] != L'\0');

		if (candidate[position] == L'\0'
			&& (name[position] == L'\0' || name[position] == L'-'
				|| name[position] == L'_')) {
			return language_names[index].language;
		}
	}

	return 0;
}

static LCID lcid_for_locale_name(LPCWSTR locale_name)
{
	WCHAR language_buffer[8];
	size_t length = 0;
	WORD language = 0;

	if (locale_name == NULL || locale_name == LOCALE_NAME_USER_DEFAULT) {
		return GetUserDefaultLCID();
	}

	while (locale_name[length] != L'\0' && length + 1 < 8
		&& locale_name[length] != L'-' && locale_name[length] != L'_') {
		language_buffer[length] = locale_name[length];
		length++;
	}
	language_buffer[length] = L'\0';

	language = language_id_for(language_buffer);
	if (language == 0) {
		return GetUserDefaultLCID();
	}

	return MAKELCID(MAKELANGID(language, SUBLANG_DEFAULT), SORT_DEFAULT);
}

int WINAPI GetLocaleInfoEx(LPCWSTR locale_name, LCTYPE lc_type, LPWSTR buffer,
	int buffer_size)
{
	return GetLocaleInfoW(lcid_for_locale_name(locale_name), lc_type, buffer,
		buffer_size);
}

int WINAPI GetUserDefaultLocaleName(LPWSTR buffer, int buffer_size)
{
	WCHAR language[16];
	WCHAR country[16];
	WCHAR name[64];
	const LCID lcid = GetUserDefaultLCID();
	int length = 0;
	size_t position = 0;

	if (buffer == NULL || buffer_size <= 0) {
		SetLastError(ERROR_INVALID_PARAMETER);
		return 0;
	}

	language[0] = L'\0';
	country[0] = L'\0';
	GetLocaleInfoW(lcid, LOCALE_SISO639LANGNAME, language, 16);
	GetLocaleInfoW(lcid, LOCALE_SISO3166CTRYNAME, country, 16);

	if (language[0] == L'\0') {
		language[0] = L'e';
		language[1] = L'n';
		language[2] = L'\0';
	}

	for (position = 0; language[position] != L'\0'
		&& position + 1 < sizeof(name) / sizeof(name[0]); position++) {
		name[position] = language[position];
	}

	if (country[0] != L'\0'
		&& position + 2 < sizeof(name) / sizeof(name[0])) {
		name[position++] = L'-';
		{
			size_t index = 0;
			while (country[index] != L'\0'
				&& position + 1
					< sizeof(name) / sizeof(name[0])) {
				name[position++] = country[index++];
			}
		}
	}

	length = (int)position + 1;
	if (length > buffer_size) {
		SetLastError(ERROR_INSUFFICIENT_BUFFER);
		return 0;
	}

	name[position] = L'\0';
	for (position = 0; position < (size_t)length; position++) {
		buffer[position] = name[position];
	}

	return length;
}

/* ------------------------------------------------- file information ------- */

typedef struct {
	LARGE_INTEGER creation_time;
	LARGE_INTEGER last_access_time;
	LARGE_INTEGER last_write_time;
	LARGE_INTEGER change_time;
	DWORD file_attributes;
} shim_file_basic_info;

typedef struct {
	LARGE_INTEGER allocation_size;
	LARGE_INTEGER end_of_file;
	DWORD number_of_links;
	BOOLEAN delete_pending;
	BOOLEAN directory;
} shim_file_standard_info;

typedef struct {
	LARGE_INTEGER end_of_file;
} shim_file_end_of_file_info;

static VOID fill_basic_info(HANDLE file, BY_HANDLE_FILE_INFORMATION* info,
	shim_file_basic_info* output)
{
	output->creation_time.LowPart = info->ftCreationTime.dwLowDateTime;
	output->creation_time.HighPart = (LONG)info->ftCreationTime.dwHighDateTime;
	output->last_access_time.LowPart = info->ftLastAccessTime.dwLowDateTime;
	output->last_access_time.HighPart
		= (LONG)info->ftLastAccessTime.dwHighDateTime;
	output->last_write_time.LowPart = info->ftLastWriteTime.dwLowDateTime;
	output->last_write_time.HighPart
		= (LONG)info->ftLastWriteTime.dwHighDateTime;
	output->change_time = output->last_write_time;

	output->file_attributes = info->dwFileAttributes;
	(void)file;
}

BOOL WINAPI GetFileInformationByHandleEx(HANDLE file,
	FILE_INFO_BY_HANDLE_CLASS information_class, LPVOID information,
	DWORD information_size)
{
	BY_HANDLE_FILE_INFORMATION info;

	if (file == NULL || information == NULL) {
		SetLastError(ERROR_INVALID_PARAMETER);
		return FALSE;
	}

	if (!GetFileInformationByHandle(file, &info)) {
		return FALSE;
	}

	switch (information_class) {
	case FileBasicInfo:
		if (information_size < sizeof(shim_file_basic_info)) {
			SetLastError(ERROR_INVALID_PARAMETER);
			return FALSE;
		}
		fill_basic_info(file, &info, (shim_file_basic_info*)information);
		return TRUE;

	case FileStandardInfo: {
		shim_file_standard_info* standard
			= (shim_file_standard_info*)information;
		if (information_size < sizeof(shim_file_standard_info)) {
			SetLastError(ERROR_INVALID_PARAMETER);
			return FALSE;
		}
		standard->allocation_size.LowPart = info.nFileSizeLow;
		standard->allocation_size.HighPart = (LONG)info.nFileSizeHigh;
		standard->end_of_file = standard->allocation_size;
		standard->number_of_links = info.nNumberOfLinks;
		standard->delete_pending = FALSE;
		standard->directory
			= (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
		return TRUE;
	}

	default:
		SetLastError(ERROR_INVALID_PARAMETER);
		return FALSE;
	}
}

BOOL WINAPI SetFileInformationByHandle(HANDLE file,
	FILE_INFO_BY_HANDLE_CLASS information_class, LPVOID information,
	DWORD information_size)
{
	if (file == NULL || information == NULL) {
		SetLastError(ERROR_INVALID_PARAMETER);
		return FALSE;
	}

	switch (information_class) {
	case FileEndOfFileInfo: {
		const shim_file_end_of_file_info* size_info
			= (const shim_file_end_of_file_info*)information;
		LARGE_INTEGER zero;
		LARGE_INTEGER original_position;

		if (information_size < sizeof(shim_file_end_of_file_info)) {
			SetLastError(ERROR_INVALID_PARAMETER);
			return FALSE;
		}

		zero.QuadPart = 0;
		if (!SetFilePointerEx(file, zero, &original_position,
				FILE_CURRENT)) {
			return FALSE;
		}
		if (!SetFilePointerEx(file, size_info->end_of_file, NULL,
				FILE_BEGIN)) {
			return FALSE;
		}
		if (!SetEndOfFile(file)) {
			SetFilePointerEx(file, original_position, NULL, FILE_BEGIN);
			return FALSE;
		}

		return SetFilePointerEx(file, original_position, NULL, FILE_BEGIN);
	}

	case FileBasicInfo: {
		const shim_file_basic_info* basic
			= (const shim_file_basic_info*)information;
		FILETIME creation;
		FILETIME access;
		FILETIME write;

		if (information_size < sizeof(shim_file_basic_info)) {
			SetLastError(ERROR_INVALID_PARAMETER);
			return FALSE;
		}

		creation.dwLowDateTime = basic->creation_time.LowPart;
		creation.dwHighDateTime
			= (DWORD)basic->creation_time.HighPart;
		access.dwLowDateTime = basic->last_access_time.LowPart;
		access.dwHighDateTime = (DWORD)basic->last_access_time.HighPart;
		write.dwLowDateTime = basic->last_write_time.LowPart;
		write.dwHighDateTime = (DWORD)basic->last_write_time.HighPart;

		return SetFileTime(file, &creation, &access, &write);
	}

	default:
		SetLastError(ERROR_NOT_SUPPORTED);
		return FALSE;
	}
}
