/*
 * Minimal Windows 8+ synchronization shim for Windows XP.
 *
 * Rust's standard library for i686-pc-windows-gnu refers to
 * WaitOnAddress/WakeByAddressSingle/WakeByAddressAll, which were introduced
 * in Windows 8 and therefore do not exist on Windows XP.  Windows XP's ntdll
 * already exports the keyed-event primitives that these APIs are built upon,
 * so they can be reimplemented on top of NtCreateKeyedEvent,
 * NtWaitForKeyedEvent and NtReleaseKeyedEvent.
 *
 * This is deliberately a last-resort compatibility layer: the semantics match
 * the documented APIs closely enough for futex-style users (Rust's std), but
 * a wake-up that races with the transition into the wait cannot be queued the
 * way the real kernel implementation does it.
 */

#include <windows.h>

typedef LONG NTSTATUS;

#define STATUS_SUCCESS ((NTSTATUS)0)
#define NT_SUCCESS(status) ((NTSTATUS)(status) >= 0)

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

static HANDLE keyed_event = NULL;
static INIT_ONCE keyed_event_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK create_keyed_event(PINIT_ONCE once, PVOID parameter,
	PVOID* context)
{
	(void)once;
	(void)parameter;
	(void)context;

	return NT_SUCCESS(NtCreateKeyedEvent(&keyed_event, MAXIMUM_ALLOWED, NULL, 0))
		&& keyed_event != NULL;
}

static VOID ensure_keyed_event(VOID)
{
	InitOnceExecuteOnce(&keyed_event_once, create_keyed_event, NULL, NULL);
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
		/* Cannot wait without the kernel primitive; pretend the value
		 * changed so callers re-check their condition instead of
		 * spinning inside the shim. */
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
		/* The caller guarantees that a waiter is queued for this
		 * address, so this release can block briefly until the hand-off
		 * completes. */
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
		/* Keep releasing until no waiter is left for this address. */
	}
}
