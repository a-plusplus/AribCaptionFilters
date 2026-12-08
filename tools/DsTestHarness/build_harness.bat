@echo off
setlocal EnableExtensions
set "ROOT=%~dp0..\.."
for %%I in ("%ROOT%") do set "ROOT=%%~fI"

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
    echo vswhere.exe not found.
    exit /b 1
)
for /f "usebackq tokens=*" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSINSTALL=%%I"
if not defined VSINSTALL (
    echo Visual Studio C++ tools not found.
    exit /b 1
)
call "%VSINSTALL%\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64 >nul

if not exist "%ROOT%\x64\Release" mkdir "%ROOT%\x64\Release"
cl /nologo /EHsc /std:c++17 /O2 /W3 /utf-8 ^
   "%~dp0DsTestHarness.cpp" ^
   /Fo"%ROOT%\obj\DsTestHarness.obj" ^
   /Fe"%ROOT%\x64\Release\DsTestHarness.exe" ^
   ole32.lib oleaut32.lib strmiids.lib uuid.lib winmm.lib
if errorlevel 1 exit /b 1

echo Built: %ROOT%\x64\Release\DsTestHarness.exe
exit /b 0
