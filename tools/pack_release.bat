@echo off
setlocal EnableExtensions
set "ROOT=%~dp0.."
for %%I in ("%ROOT%") do set "ROOT=%%~fI"

set "OUTBASE=%ROOT%\dist"
set "PKGDIR=%OUTBASE%\AribCaptionFilters-x64"
set "ZIPPATH=%OUTBASE%\AribCaptionFilters-x64.zip"

if not exist "%ROOT%\x64\Release\AribTsSplitter.ax" (
    echo [ERROR] x64\Release\AribTsSplitter.ax not found. Run build_release.bat or tools\build_all.bat first.
    exit /b 1
)
if not exist "%ROOT%\x64\Release\AribCaptionRenderer.ax" (
    echo [ERROR] x64\Release\AribCaptionRenderer.ax not found. Run build_release.bat or tools\build_all.bat first.
    exit /b 1
)

if exist "%PKGDIR%" rmdir /s /q "%PKGDIR%"
if exist "%ZIPPATH%" del /q "%ZIPPATH%"
mkdir "%PKGDIR%"

copy /y "%ROOT%\x64\Release\AribTsSplitter.ax" "%PKGDIR%\" >nul
copy /y "%ROOT%\x64\Release\AribCaptionRenderer.ax" "%PKGDIR%\" >nul
copy /y "%ROOT%\tools\dist\install.bat" "%PKGDIR%\" >nul
copy /y "%ROOT%\tools\dist\uninstall.bat" "%PKGDIR%\" >nul
copy /y "%ROOT%\README.md" "%PKGDIR%\" >nul
copy /y "%ROOT%\LICENSE" "%PKGDIR%\" >nul
copy /y "%ROOT%\THIRD_PARTY_LICENSES.txt" "%PKGDIR%\" >nul

powershell -NoProfile -ExecutionPolicy Bypass -Command "Compress-Archive -Path '%PKGDIR%\*' -DestinationPath '%ZIPPATH%' -Force"
if errorlevel 1 (
    echo [ERROR] Failed to create ZIP archive.
    exit /b 1
)

echo.
echo ============================================================
echo  Package created successfully:
echo    Folder : %PKGDIR%
echo    Archive: %ZIPPATH%
for %%F in ("%ZIPPATH%") do echo    Size   : %%~zF bytes
echo ============================================================
exit /b 0
