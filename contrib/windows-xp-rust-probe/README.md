# Windows XP Rust toolchain probe

This small standalone crate checks whether the current stable Rust MSVC toolchain,
combined with [`thunk-rs`](https://github.com/felixmaker/thunk), can produce a
32-bit executable whose PE subsystem version is Windows XP (5.01). The workflow
also compiles for Prescott to verify the Rust CPU target setting.

It is deliberately outside the root Cargo workspace. A successful probe only
validates the Rust executable path; it does **not** validate Newsboat's Rust
static library, its C++ linkage, its POSIX APIs, its dependencies, or runtime
behavior on an actual XP machine. Those remain separate gates.
