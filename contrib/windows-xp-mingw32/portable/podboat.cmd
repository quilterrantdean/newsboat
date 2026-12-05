@echo off
rem ---------------------------------------------------------------------------
rem Portable launcher for Podboat, the podcast downloader of the XP build.
rem Keeps the podcast queue next to the executables, matching newsboat.cmd.
rem ---------------------------------------------------------------------------
setlocal
set "HERE=%~dp0"

"%HERE%podboat.exe" -q "%HERE%queue" %*

endlocal
