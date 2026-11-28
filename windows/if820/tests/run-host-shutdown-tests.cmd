@echo off
setlocal
cd /d "%~dp0.."
set "VSCMD="
for /f "usebackq tokens=*" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSCMD=%%i\Common7\Tools\VsDevCmd.bat"
if not defined VSCMD exit /b 1
call "%VSCMD%" -arch=x64 -host_arch=x64 >nul
if errorlevel 1 exit /b 1
set "BTSTACKLIB=%~1"
if not defined BTSTACKLIB set "BTSTACKLIB=build\host\Release\btstack.lib"
if not exist "%BTSTACKLIB%" (
  echo Build the IF820 host Release target before running this offline BTstack integration test.
  exit /b 1
)
if not exist "build-tests" mkdir "build-tests"
rem Compile the same HCI implementation with a fixture state accessor.
cl /nologo /std:c11 /MT /Od /Zi /D_CRT_SECURE_NO_WARNINGS /Ihost /Ideps\btstack\src /c /Fo:build-tests\shutdown-hci.obj /Fd:build-tests\shutdown-hci.pdb tests\shutdown_hci_fixture.c
if errorlevel 1 exit /b 1
cl /nologo /W4 /WX /std:c11 /MT /Od /RTC1 /Zi /Ihost /Ihost\src /Ideps\btstack\src /Ideps\btstack\platform\windows /Fe:build-tests\host-shutdown.exe /Fo:build-tests\ /Fd:build-tests\host-shutdown.pdb tests\test_host_shutdown.c build-tests\shutdown-hci.obj "%BTSTACKLIB%"
if errorlevel 1 exit /b 1
build-tests\host-shutdown.exe
exit /b %errorlevel%
