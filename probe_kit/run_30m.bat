@echo off
setlocal
set "KIT=%~dp0"
set "OPENNOW_NVST_TRACE=1"
set "CLAUNCHER_HTTP_TRACE=1"

echo === Pelna sesja: Endfield, 1800 s, wszystkie logi ===
call "%KIT%start.bat" --game endfield --seconds 1800 --release
exit /b %ERRORLEVEL%
