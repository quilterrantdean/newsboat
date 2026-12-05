# Windows XP compatibility layer for the MinGW32 build

Newsboat's Windows x86 binaries are produced with a current MinGW-w64 toolchain
and Rust's `i686-pc-windows-gnu` target. Both assume a much newer Windows than
Windows XP:

- the PE header defaults to a modern subsystem version, and
- the C++ runtime, libstdc++ and Rust's `std` import APIs that first appeared
  in Windows Vista, 7, 8 or 10.

The workflow in `.github/workflows/windows_xp_rust_probe.yml` therefore

1. links with `-Wl,--subsystem,console:5.01` so the loader accepts the image on
   XP,
2. links `windows-xp-api-shim.c` (compiled to `windows-xp-api-shim.o`), which
   implements the post-XP entry points that the binaries reference, using only
   primitives that XP's kernel and ntdll provide, and
3. links every third-party dependency statically (SQLite, libcurl with the
   OpenSSL backend, ncursesw, STFL, libxml2, json-c, gettext, libiconv, zlib,
   libwinpthread, libstdc++ and libgcc), so the resulting executables import
   nothing but the system DLLs that Windows XP ships.

`wcwidth.c`/`wcwidth.h` are used when building STFL against the MinGW ncurses
port.

## What the shim implements

| API | Windows XP replacement |
| --- | --- |
| `WaitOnAddress`, `WakeByAddressSingle`, `WakeByAddressAll` | ntdll keyed events (`NtCreateKeyedEvent`, `NtWaitForKeyedEvent`, `NtReleaseKeyedEvent`) |
| `InitOnceBeginInitialize`, `InitOnceComplete`, `InitOnceExecuteOnce` | interlocked state plus a critical section |
| `BCryptGenRandom`, `ProcessPrng` | `RtlGenRandom` (`SystemFunction036`, advapi32) |
| `FlsAlloc`, `FlsFree`, `FlsGetValue`, `FlsSetValue` | the older TLS slots |
| `CreateWaitableTimerExW` | `CreateWaitableTimerW` |
| `GetSystemTimePreciseAsFileTime` | `GetSystemTimeAsFileTime` |
| `SetThreadStackGuarantee` | no-op |
| `GetFileInformationByHandleEx` (`FileBasicInfo`, `FileStandardInfo`) | `GetFileInformationByHandle` |
| `SetFileInformationByHandle` (`FileEndOfFileInfo`, `FileBasicInfo`) | `SetFilePointerEx`/`SetEndOfFile` and `SetFileTime` |
| `GetLocaleInfoEx`, `GetUserDefaultLocaleName` | the LCID-based `GetLocaleInfoW`/`GetLocaleInfoW` equivalents |
| `CreateSymbolicLinkW` | forwards to the system function when present, otherwise `ERROR_NOT_SUPPORTED` |
| `if_nametoindex`, `if_indextoname` | XP has no interface-name table; the lookup reports "no such interface" and callers fall back to numeric scope ids |
| `GetFinalPathNameByHandleW` | rebuilt from `NtQueryInformationFile(FileNameInformation)` and `QueryDosDeviceW` |
| `CompareStringOrdinal`, `GetSystemDefaultLocaleName`, `GetUserPreferredUILanguages` | ordinal comparison and BCP-47 names assembled from the LCID-based locale calls |
| `InitializeProcThreadAttributeList`, `UpdateProcThreadAttribute`, `DeleteProcThreadAttributeList` | XP's `CreateProcess` honours none of the attributes, so they are accepted and dropped |
| `IsThreadAFiber` | reads the fiber data word the TEB already holds |
| `GetProcessGroupAffinity`, `GetThreadGroupAffinity` | XP has a single processor group |
| `GetHostNameW` | `gethostname` plus `MultiByteToWideChar` |
| `GetTimeZoneInformationForYear` | the current XP time-zone rules, reported for every year |
| `wcscpy_s`, `wcsncpy_s`, `mbstowcs_s`, `wcstombs_s`, `freopen_s` | the "secure" CRT only exists from msvcrt 8.0; reimplemented with the documented checks |
| `GetTickCount64`, `InitializeCriticalSectionEx`, `GetDynamicTimeZoneInformation` | the XP-era functions with the same semantics |
| SRW locks and condition variables | critical sections and counting semaphores |

Because some MinGW import libraries expose import pointers (`__imp__...`) in
addition to direct thunk symbols, the shim publishes those pointers as well and
the link step uses `-Wl,--allow-multiple-definition`. The shim is passed to the
linker as an object file *before* the static libraries: Rust's staticlib bundles
its own `bcryptprimitives` import stubs, and those would otherwise win and keep
`ProcessPrng` imported from a DLL that XP does not have.

## Known approximations

These are compatibility shims, not reimplementations of the NT kernel:

- `WaitOnAddress`/`WakeByAddress*` cannot close the race between comparing the
  value and queueing on the keyed event; the same trade-off applies to other
  third-party XP shims.
- `SetFileInformationByHandle` supports resizing and timestamps, but not
  delete-on-close or rename information.
- Locale names are mapped to LCIDs through a small language table and fall back
  to the user default locale when the name is unknown.
- Symbolic links are not available on XP; creating one fails with
  `ERROR_NOT_SUPPORTED`.

## Verification status

CI builds `newsboat.exe` and `podboat.exe`, checks that both are 32-bit PE
images with subsystem 5.01, and audits their import tables against a list of
post-XP DLLs and functions (the audit fails the build if anything slips
through). The staging step additionally fails the build if either executable
imports anything other than a Windows system DLL, so the artifact
`newsboat-windows-xp-mingw32-experimental` is just `newsboat.exe`,
`podboat.exe` and a short `README-windows-xp.txt`: unpack the directory anywhere
and run, with no DLLs to carry along.

The import tables currently reference only `KERNEL32.dll`, `USER32.dll`,
`ADVAPI32.dll`, `WS2_32.dll`, `IPHLPAPI.DLL`, `USERENV.dll`, `NTDLL.dll` and
`msvcrt.dll`.

TLS comes from a statically linked OpenSSL 1.1.1, so the build speaks TLS 1.0
through TLS 1.2 rather than the TLS 1.0 that XP's own Schannel stops at. The
Mozilla CA bundle is embedded into libcurl at build time (`--with-ca-embed`), so
certificate verification does not depend on the root store of Windows XP.

The shim cannot help here: a DLL's imports are bound to the exporting system
DLL, not to symbols in `newsboat.exe`. That is why the build now links these
libraries statically instead of shipping them next to the executables; the
references land in `newsboat.exe` itself, where the shim can satisfy them.

Because libwinpthread, libstdc++ and the Rust standard library were compiled
against headers that mark the Vista-era functions as `dllimport`, their objects
call through the import pointers (`__imp__GetTickCount64@0`,
`__imp__InitializeConditionVariable@4`, ...) rather than the plain symbols. The
shim publishes those pointers too, so the calls reach the shim instead of the
`kernel32` import table; without them the executables link, but still list
`GetTickCount64`, `InitializeConditionVariable`, `SleepConditionVariableCS`,
`WakeConditionVariable` and `InitializeCriticalSectionEx` as kernel32 imports
and fail to start on XP.

**A green CI run is not proof of XP compatibility.** It cannot exercise the
runtime behaviour of the shims, the bundled third-party DLLs or the application
itself. Those still have to be tested on a real Windows XP SP3 x86 installation
(or a VM).
