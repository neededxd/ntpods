@echo off
setlocal
cd /d "%~dp0.."
set "VSCMD="
for /f "usebackq tokens=*" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSCMD=%%i\Common7\Tools\VsDevCmd.bat"
if not defined VSCMD exit /b 1
call "%VSCMD%" -arch=x64 -host_arch=x64 >nul
if errorlevel 1 exit /b 1
if not exist "build-tests" mkdir "build-tests"
cl /nologo /W4 /WX /std:c11 /Od /RTC1 /Zi /Ihost\src /Fe:build-tests\connection-diagnostics.exe /Fo:build-tests\ /Fd:build-tests\connection-diagnostics.pdb tests\test_connection_diagnostics.c
if errorlevel 1 exit /b 1
build-tests\connection-diagnostics.exe
exit /b %errorlevel%
