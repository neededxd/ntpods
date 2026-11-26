@echo off
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\Set-Autostart.ps1" -Action Install %*
if errorlevel 1 pause
