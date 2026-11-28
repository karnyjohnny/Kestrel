@echo off
setlocal
set "KIT=%~dp0"
set "GFN_SESSION_AUTH_DIR=%KIT%state"
set "CLUNCHER_HTTP_TRACE_FILE=%KIT%state\http_trace.jsonl"
set "N3350_PROBE=%KIT%stream_probe.exe"

set "PY=%KIT%..\tools\python\.venv\Scripts\python.exe"
if not exist "%PY%" set "PY=python"

cd /d "%KIT%"
"%PY%" run_helper.py %*
