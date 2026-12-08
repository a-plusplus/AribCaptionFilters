@echo off
setlocal EnableExtensions
set "DIR=%~dp0"

net session >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Administrator privileges are required.
    echo Right-click uninstall.bat and select "Run as administrator".
    pause
    exit /b 1
)

if exist "%DIR%AribCaptionRenderer.ax" (
    echo Unregistering AribCaptionRenderer.ax...
    regsvr32 /s /u "%DIR%AribCaptionRenderer.ax"
)
if exist "%DIR%AribTsSplitter.ax" (
    echo Unregistering AribTsSplitter.ax...
    regsvr32 /s /u "%DIR%AribTsSplitter.ax"
)

echo.
echo [OK] Unregistered AribCaptionFilters.
echo You can now remove them from MPC-BE External Filters and delete this folder.
echo.
pause
exit /b 0
