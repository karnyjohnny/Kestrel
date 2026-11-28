@echo off
setlocal
set "KIT=%~dp0"
set "GFN_SESSION_AUTH_DIR=%KIT%state"
set "CLUNCHER_HTTP_TRACE_FILE=%KIT%state\http_trace.jsonl"
set "N3350_PROBE=%KIT%stream_probe.exe"

set "PY=%KIT%..\tools\python\.venv\Scripts\python.exe"
if not exist "%PY%" set "PY=python"

cd /d "%KIT%"

rem Jeśli pierwszy argument to podkomenda — przekaż dalej, inaczej dodaj "run".
set "FIRST=%~1"
set "PREFIX=run"
if /I "%FIRST%"=="login" set "PREFIX="
if /I "%FIRST%"=="games" set "PREFIX="
if /I "%FIRST%"=="token-info" set "PREFIX="
if /I "%FIRST%"=="status" set "PREFIX="
if /I "%FIRST%"=="release" set "PREFIX="
if /I "%FIRST%"=="handoff" set "PREFIX="
if /I "%FIRST%"=="--help" set "PREFIX="
if /I "%FIRST%"=="-h" set "PREFIX="

echo === clauncher (probe_kit) ===
"%PY%" run_clauncher.py %PREFIX% %*
exit /b %ERRORLEVEL%
