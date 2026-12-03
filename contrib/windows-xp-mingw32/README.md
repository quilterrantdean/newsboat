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
| `BCryptGenRandom` | `RtlGenRandom` (`SystemFunction036`, advapi32) |
| `FlsAlloc`, `FlsFree`, `FlsGetValue`, `FlsSetValue` | the older TLS slots |
| `CreateWaitableTimerExW` | `CreateWaitableTimerW` |
| `GetSystemTimePreciseAsFileTime` | `GetSystemTimeAsFileTime` |
| `SetThreadStackGuarantee` | no-op |
| `GetFileInformationByHandleEx` (`FileBasicInfo`, `FileStandardInfo`) | `GetFileInformationByHandle` |
| `SetFileInformationByHandle` (`FileEndOfFileInfo`, `FileBasicInfo`) | `SetFilePointerEx`/`SetEndOfFile` and `SetFileTime` |
| `GetLocaleInfoEx`, `GetUserDefaultLocaleName` | the LCID-based `GetLocaleInfoW`/`GetLocaleInfoW` equivalents |
| `CreateSymbolicLinkW` | forwards to the system function when present, otherwise `ERROR_NOT_SUPPORTED` |

Because some MinGW import libraries expose import pointers (`__imp__...`) in
addition to direct thunk symbols, the link step uses
`-Wl,--allow-multiple-definition` and the shim publishes the corresponding
import pointer for `InitOnceExecuteOnce`. Otherwise that one API would still be
imported from `kernel32.dll` and the executable would refuse to start on XP.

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
through). The binaries are uploaded as
`newsboat-windows-xp-mingw32-experimental`.

**A green CI run is not proof of XP compatibility.** It cannot exercise the
runtime behaviour of the shims, the bundled third-party DLLs (curl, sqlite,
ncursesw, gettext, iconv) or the application itself. Those still have to be
tested on a real Windows XP SP3 x86 installation (or a VM).
