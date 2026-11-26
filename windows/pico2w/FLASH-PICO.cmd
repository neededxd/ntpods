@echo off
setlocal
echo NTPods Pico 2 W firmware installer
echo Hold BOOTSEL while plugging in the Pico 2 W, then release it.
echo This replaces the firmware on the selected Pico 2 W.
echo.
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\Flash-Pico.ps1" %*
set "flash_result=%errorlevel%"
echo.
if not "%flash_result%"=="0" echo Flashing did not finish. Read the message above before retrying.
pause
exit /b %flash_result%
