@echo off
cd /d "%~dp0.."
python tools\live_harness.py
if errorlevel 1 pause
