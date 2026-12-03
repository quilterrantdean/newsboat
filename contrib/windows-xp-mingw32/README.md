# Windows XP compatibility layer for the MinGW32 build

Newsboat's Windows x86 binaries are produced with a current MinGW-w64 toolchain
and Rust's `i686-pc-windows-gnu` target. Both assume a much newer Windows than
Windows XP:

- the PE header defaults to a modern subsystem version, and
- the C++ runtime, libstdc++ and Rust's `std` import APIs that first appeared
  in Windows Vista, 7, 8 or 10.

The workflow in `.github/workflows/windows_xp_rust_probe.yml` therefore

1. links with `-Wl,--subsystem,console:5.01` so the loader accepts the image on
   XP, and
2. links `windows-xp-api-shim.c` (built as `libxpcompat.a`), which implements
   the post-XP entry points that the binaries reference, using only primitives
   that XP's kernel and ntdll provide.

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
through). The artifact `newsboat-windows-xp-mingw32-experimental` contains the
two executables together with every MinGW DLL they need, so it can be unpacked
and run as-is; running the `.exe` files without those DLLs fails with "unable to
locate component".

The same audit also inspects every MinGW runtime DLL that the executables import
and reports (as warnings) the ones that still reference post-XP APIs. At the
time of writing those were:

| DLL | Post-XP imports |
| --- | --- |
| `libwinpthread-1.dll` | `GetTickCount64` |
| `libstdc++-6.dll` | `GetDynamicTimeZoneInformation` |
| `libsqlite3-0.dll` | SRW locks, `GetTickCount64` |
| `libcurl-4.dll` | SRW locks, condition variables, `InitializeCriticalSectionEx`, `BCryptGenRandom` (from `bcrypt.dll`) |

The shim cannot help here: a DLL's imports are bound to the exporting system
DLL, not to symbols in `newsboat.exe`. Resolving those requires either linking
these libraries statically (so the shim can satisfy the references) or shipping
builds of them that target XP.

**A green CI run is not proof of XP compatibility.** It cannot exercise the
runtime behaviour of the shims, the bundled third-party DLLs or the application
itself. Those still have to be tested on a real Windows XP SP3 x86 installation
(or a VM).
