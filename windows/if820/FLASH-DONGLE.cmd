@echo off
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\Flash-Bridge.ps1" -EnterBootloader %*
if errorlevel 1 pause
