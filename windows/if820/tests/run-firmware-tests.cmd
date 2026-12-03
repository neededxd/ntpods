@echo off
setlocal
cd /d "%~dp0.."
set "VSCMD="
for /f "usebackq tokens=*" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSCMD=%%i\Common7\Tools\VsDevCmd.bat"
if not defined VSCMD (
  echo Install Visual Studio C++ Build Tools to run native firmware tests.
  exit /b 1
)
call "%VSCMD%" -arch=x64 -host_arch=x64 >nul
if errorlevel 1 exit /b 1
if not exist "build-tests" mkdir "build-tests"
cl /nologo /W4 /WX /std:c11 /Od /RTC1 /Zi /Itests\firmware_stubs /Fe:build-tests\firmware-frames.exe /Fo:build-tests\ /Fd:build-tests\firmware-frames.pdb tests\test_firmware_frames.c
if errorlevel 1 exit /b 1
build-tests\firmware-frames.exe
if errorlevel 1 exit /b 1
cl /nologo /W4 /WX /std:c11 /Od /RTC1 /Zi /Itests\firmware_stubs /Fe:build-tests\firmware-audio-gain.exe /Fo:build-tests\ /Fd:build-tests\firmware-audio-gain.pdb tests\test_firmware_audio_gain.c
if errorlevel 1 exit /b 1
build-tests\firmware-audio-gain.exe
if errorlevel 1 exit /b 1
cl /nologo /W4 /WX /std:c11 /Od /RTC1 /Zi /Fe:build-tests\usb-recovery.exe /Fo:build-tests\ /Fd:build-tests\usb-recovery.pdb tests\test_usb_recovery.c
if errorlevel 1 exit /b 1
build-tests\usb-recovery.exe
exit /b %errorlevel%
