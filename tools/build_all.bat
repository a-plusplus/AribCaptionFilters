@echo off
setlocal EnableExtensions
set "ROOT=%~dp0.."
for %%I in ("%ROOT%") do set "ROOT=%%~fI"
cd /d "%ROOT%"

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

if defined BaseClassesDir set "BASECLASSES=%BaseClassesDir%"
if defined BASECLASSES goto :have_bc
for %%I in ("%ROOT%\..\third_party\Windows-classic-samples") do set "SAMPLES=%%~fI"
set "BASECLASSES=%SAMPLES%\Samples\Win7Samples\multimedia\directshow\baseclasses"
:have_bc

if exist "%ROOT%\x64\Release\AribTsSplitter.ax" del "%ROOT%\x64\Release\AribTsSplitter.ax" 2>nul
if exist "%ROOT%\x64\Release\AribTsSplitter.ax" (
    echo [ERROR] AribTsSplitter.ax is locked by another process. Close MPC-BE or GraphStudioNext.
    exit /b 2
)
if exist "%ROOT%\x64\Release\AribCaptionRenderer.ax" del "%ROOT%\x64\Release\AribCaptionRenderer.ax" 2>nul
if exist "%ROOT%\x64\Release\AribCaptionRenderer.ax" (
    echo [ERROR] AribCaptionRenderer.ax is locked by another process. Close MPC-BE or GraphStudioNext.
    exit /b 2
)

echo Building AribCaptionFilters (AribTsSplitter + AribCaptionRenderer, Release x64)...
msbuild "%ROOT%\AribCaptionFilters.sln" /p:Configuration=Release /p:Platform=x64 /p:BaseClassesDir="%BASECLASSES%" /m /nologo /verbosity:minimal
if errorlevel 1 exit /b 1

if not exist "%ROOT%\x64\Release\AribTsSplitter.ax" (
    if exist "%ROOT%\x64\Release\AribTsSplitter.dll" copy /y "%ROOT%\x64\Release\AribTsSplitter.dll" "%ROOT%\x64\Release\AribTsSplitter.ax" >nul
)
if not exist "%ROOT%\x64\Release\AribTsSplitter.ax" (
    echo [ERROR] AribTsSplitter.ax not produced.
    exit /b 1
)
if not exist "%ROOT%\x64\Release\AribCaptionRenderer.ax" (
    if exist "%ROOT%\x64\Release\AribCaptionRenderer.dll" copy /y "%ROOT%\x64\Release\AribCaptionRenderer.dll" "%ROOT%\x64\Release\AribCaptionRenderer.ax" >nul
)
if not exist "%ROOT%\x64\Release\AribCaptionRenderer.ax" (
    echo [ERROR] AribCaptionRenderer.ax not produced.
    exit /b 1
)

echo Building DsTestHarness (Release x64)...
cl /nologo /EHsc /std:c++17 /O2 /W3 /utf-8 /I"%ROOT%\common" ^
   "%ROOT%\tools\DsTestHarness\DsTestHarness.cpp" ^
   /Fo"%ROOT%\obj\DsTestHarness.obj" ^
   /Fe"%ROOT%\x64\Release\DsTestHarness.exe" ^
   ole32.lib oleaut32.lib strmiids.lib uuid.lib winmm.lib
if errorlevel 1 exit /b 1

echo Build OK: AribTsSplitter.ax + AribCaptionRenderer.ax + DsTestHarness.exe
exit /b 0
