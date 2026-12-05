@echo off
rem ---------------------------------------------------------------------------
rem Portable launcher for the Windows XP build of Newsboat.
rem
rem newsboat.exe on its own uses %HOME%\.newsboat (urls, config, cache.db).
rem This wrapper keeps everything in the folder it is started from, so the
rem whole directory can be copied to a USB stick or another machine.
rem
rem Put a plain text file called "urls" next to this script, one feed URL per
rem line, and double-click this file.
rem ---------------------------------------------------------------------------
setlocal
set "HERE=%~dp0"

set "URLS=%HERE%urls"
if not exist "%URLS%" if exist "%HERE%urls.txt" set "URLS=%HERE%urls.txt"

if not exist "%URLS%" (
	echo.
	echo Create a plain text file called "urls" in this folder with one feed
	echo URL per line, for example:
	echo.
	echo     https://hnrss.org/frontpage
	echo.
	pause
	exit /b 1
)

if not exist "%HERE%config" type nul >"%HERE%config"

rem Only used when the build gets a bundled CA file; harmless otherwise, since
rem this build embeds the CA bundle in the executable.
if exist "%HERE%ca-bundle.crt" set "CURL_CA_BUNDLE=%HERE%ca-bundle.crt"

"%HERE%newsboat.exe" ^
	-u "%URLS%" ^
	-c "%HERE%cache.db" ^
	-C "%HERE%config" ^
	--queue-file "%HERE%queue" ^
	--search-history-file "%HERE%search-history" ^
	--cmdline-history-file "%HERE%history" ^
	%*

endlocal
