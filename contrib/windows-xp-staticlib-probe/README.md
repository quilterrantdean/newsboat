# Windows XP Rust static-library probe

This companion probe checks the integration point Newsboat uses: a Rust
`staticlib` linked into a C++ executable. It is built for 32-bit MSVC, targets
Prescott, uses `thunk-rs` in library mode, and the workflow supplies VC-LTL5 and
YY-Thunks to the final C++ link.

A passing build and run on the modern GitHub runner checks compiler/linker
interoperability and the PE subsystem declaration, but does not prove runtime
compatibility on XP or validate Newsboat's POSIX-dependent code and third-party
libraries.
