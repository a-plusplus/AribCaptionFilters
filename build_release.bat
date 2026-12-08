@echo off
rem ============================================================
rem  AribCaptionFilters / AribTsSplitter one-click build (Release x64)
rem  - Requires: Visual Studio 2022 OR Build Tools for VS 2022
rem    with the "Desktop development with C++" workload.
rem  - Builds BaseClasses (Windows-classic-samples) first,
rem    then AribTsSplitter.ax. Everything in Release x64.
rem ============================================================
setlocal EnableExtensions
set "ROOT=%~dp0"
cd /d "%ROOT%"

rem --- 1. Locate Visual Studio / Build Tools -------------------
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto :no_vs
for /f "usebackq tokens=*" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSINSTALL=%%I"
if not defined VSINSTALL goto :no_vs
if not exist "%VSINSTALL%\Common7\Tools\VsDevCmd.bat" goto :no_vs
call "%VSINSTALL%\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64 >nul

rem --- 2. Locate Windows-classic-samples ------------------------
rem If the BaseClassesDir environment variable is set, it wins:
rem it must point at the "baseclasses" folder itself.
if defined BaseClassesDir set "BASECLASSES=%BaseClassesDir%"
if defined BaseClassesDir goto :check_samples
for %%I in ("%ROOT%..\third_party\Windows-classic-samples") do set "SAMPLES=%%~fI"
set "BASECLASSES=%SAMPLES%\Samples\Win7Samples\multimedia\directshow\baseclasses"
:check_samples
if exist "%BASECLASSES%\streams.h" goto :have_samples
if defined BaseClassesDir goto :no_samples
where git >nul 2>nul
if errorlevel 1 goto :no_git
echo Cloning Windows-classic-samples (one time only)...
git clone --depth 1 https://github.com/microsoft/Windows-classic-samples.git "%SAMPLES%"
if errorlevel 1 goto :fail
:have_samples

rem --- 3. Build BaseClasses from source (Release x64) ----------
rem The samples ship an old-format baseclasses.vcproj (VS2008)
rem that msbuild cannot build directly, so we compile the
rem sources with our own StrmBase.vcxproj instead. The output
rem strmbase.lib lands in the baseclasses folder (x64\Release),
rem where AribTsSource.vcxproj looks for it first.
echo Building BaseClasses (Release x64)...
msbuild "%ROOT%StrmBase.vcxproj" /p:Configuration=Release /p:Platform=x64 /p:BaseClassesDir="%BASECLASSES%" /m /nologo /verbosity:minimal
if errorlevel 1 goto :fail

rem --- 3b. Locate / build libaribcaption (DirectWrite, Release x64) ---
if defined LibAribCaptionDir set "ARIBCC=%LibAribCaptionDir%"
if not defined ARIBCC (
    for %%I in ("%ROOT%..\third_party\libaribcaption") do set "ARIBCC=%%~fI"
)
if not exist "%ARIBCC%\CMakeLists.txt" (
    where git >nul 2>nul
    if errorlevel 1 (
        if exist "%ProgramFiles%\Git\cmd\git.exe" (
            "%ProgramFiles%\Git\cmd\git.exe" clone --depth 1 https://github.com/xqq/libaribcaption.git "%ARIBCC%"
        ) else (
            goto :no_git
        )
    ) else (
        git clone --depth 1 https://github.com/xqq/libaribcaption.git "%ARIBCC%"
    )
    if errorlevel 1 goto :fail
)
if not exist "%ARIBCC%\build_x64\Release\aribcaption.lib" (
    echo Building libaribcaption (DirectWrite, Release x64)...
    cmake -S "%ARIBCC%" -B "%ARIBCC%\build_x64" -G "Visual Studio 17 2022" -A x64 -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded -DARIBCC_USE_DIRECTWRITE=ON -DARIBCC_BUILD_TESTS=OFF -DARIBCC_SHARED_LIBRARY=OFF
    if errorlevel 1 goto :fail
    cmake --build "%ARIBCC%\build_x64" --config Release --parallel
    if errorlevel 1 goto :fail
)

rem --- 4. Build AribTsSplitter (Release x64) -------------------
rem Delete the previous output first, so a stale .ax can never
rem survive a failed or skipped link and masquerade as new.
rem If the delete fails, the file is loaded by a running
rem MPC-BE / GraphStudioNext (possibly a hung leftover process).
if exist "%ROOT%x64\Release\AribTsSplitter.ax" del "%ROOT%x64\Release\AribTsSplitter.ax" 2>nul
if exist "%ROOT%x64\Release\AribTsSplitter.ax" goto :ax_locked
if exist "%ROOT%x64\Release\AribTsSplitter.dll" del "%ROOT%x64\Release\AribTsSplitter.dll" 2>nul
if exist "%ROOT%x64\Release\AribCaptionRenderer.ax" del "%ROOT%x64\Release\AribCaptionRenderer.ax" 2>nul
if exist "%ROOT%x64\Release\AribCaptionRenderer.ax" goto :ax_locked
if exist "%ROOT%x64\Release\AribCaptionRenderer.dll" del "%ROOT%x64\Release\AribCaptionRenderer.dll" 2>nul
echo Building AribCaptionFilters (Release x64)...
msbuild "%ROOT%AribCaptionFilters.sln" /p:Configuration=Release /p:Platform=x64 /p:BaseClassesDir="%BASECLASSES%" /m /nologo /verbosity:minimal
if errorlevel 1 goto :fail

rem --- 5. Make sure the .ax exists --------------------------------
rem Depending on the environment the link output may come out as
rem .dll even though the project asks for .ax.
rem A DirectShow filter is a plain DLL, so copying is enough.
if not exist "%ROOT%x64\Release\AribTsSplitter.ax" (
    if exist "%ROOT%x64\Release\AribTsSplitter.dll" copy /y "%ROOT%x64\Release\AribTsSplitter.dll" "%ROOT%x64\Release\AribTsSplitter.ax" >nul
)
if not exist "%ROOT%x64\Release\AribTsSplitter.ax" goto :no_ax
if not exist "%ROOT%x64\Release\AribCaptionRenderer.ax" (
    if exist "%ROOT%x64\Release\AribCaptionRenderer.dll" copy /y "%ROOT%x64\Release\AribCaptionRenderer.dll" "%ROOT%x64\Release\AribCaptionRenderer.ax" >nul
)
if not exist "%ROOT%x64\Release\AribCaptionRenderer.ax" goto :no_ax

echo.
echo ============================================================
echo  Build succeeded:
echo    %ROOT%x64\Release\AribTsSplitter.ax
for %%F in ("%ROOT%x64\Release\AribTsSplitter.ax") do echo    Built: %%~tF  (%%~zF bytes)
echo    %ROOT%x64\Release\AribCaptionRenderer.ax
for %%F in ("%ROOT%x64\Release\AribCaptionRenderer.ax") do echo    Built: %%~tF  (%%~zF bytes)
echo    (Check that the date/time above is from this run.)
echo.
echo  Next steps:
echo    1. Open an ADMINISTRATOR command prompt and run:
echo         regsvr32 "%ROOT%x64\Release\AribTsSplitter.ax"
echo         regsvr32 "%ROOT%x64\Release\AribCaptionRenderer.ax"
echo    2. Start graphstudionext64.exe or MPC-BE to test.
echo ============================================================
pause
exit /b 0

:no_vs
echo.
echo Visual Studio 2022 / Build Tools with C++ was not found.
echo Install "Build Tools for Visual Studio 2022" (free, no IDE)
echo with the "Desktop development with C++" workload:
echo   https://aka.ms/vs/17/release/vs_BuildTools.exe
echo A full Visual Studio 2022 Community install also works.
echo Then run this script again.
pause
exit /b 1

:no_samples
echo.
echo BaseClassesDir is set to:
echo   %BaseClassesDir%
echo but streams.h was not found there. Point BaseClassesDir at
echo the "baseclasses" folder of Windows-classic-samples
echo (the folder that contains streams.h) and run again.
pause
exit /b 1

:no_git
echo.
echo git was not found, and Windows-classic-samples is not in place.
echo Either install Git for Windows, or download the ZIP from
echo   https://github.com/microsoft/Windows-classic-samples
echo and extract it so that this folder exists:
echo   %SAMPLES%
echo Then run this script again.
pause
exit /b 1

:no_ax
echo.
echo Build finished but AribTsSplitter.ax was not produced.
echo Please send back a listing of the x64\Release folder.
pause
exit /b 1

:ax_locked
echo.
echo The old AribTsSplitter.ax could not be deleted:
echo   %ROOT%x64\Release\AribTsSplitter.ax
echo It is probably loaded by MPC-BE or GraphStudioNext.
echo Close them first (check Task Manager for a leftover
echo hung MPC-BE process), then run this script again.
pause
exit /b 1

:fail
echo.
echo Build FAILED. Please copy the error lines above exactly
echo as shown and send them back.
pause
exit /b 1
