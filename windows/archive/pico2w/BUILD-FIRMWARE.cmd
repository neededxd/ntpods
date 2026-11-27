@echo off
setlocal
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\Build-Firmware.ps1" %*
set "build_result=%errorlevel%"
pause
exit /b %build_result%
