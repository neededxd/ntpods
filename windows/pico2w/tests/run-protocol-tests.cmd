@echo off
setlocal
cd /d "%~dp0.."
set "VSCMD="
for /f "usebackq tokens=*" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSCMD=%%i\Common7\Tools\VsDevCmd.bat"
if not defined VSCMD (
  echo Install Visual Studio C++ Build Tools to run native protocol tests.
  exit /b 1
)
call "%VSCMD%" -arch=x64 -host_arch=x64 >nul
if errorlevel 1 exit /b 1
if not exist "build\tests" mkdir "build\tests"
cl /nologo /W4 /WX /std:c11 /Od /RTC1 /Zi /Fe:build\tests\protocol-tests.exe /Fo:build\tests\ /Fd:build\tests\protocol-tests.pdb tests\test_protocol.c firmware\src\ntpods_protocol.c
if errorlevel 1 exit /b 1
build\tests\protocol-tests.exe
exit /b %errorlevel%
