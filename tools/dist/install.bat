@echo off
setlocal EnableExtensions
set "DIR=%~dp0"

net session >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Administrator privileges are required.
    echo Right-click install.bat and select "Run as administrator".
    pause
    exit /b 1
)

if not exist "%DIR%AribTsSplitter.ax" (
    echo [ERROR] AribTsSplitter.ax not found in %DIR%
    pause
    exit /b 1
)
if not exist "%DIR%AribCaptionRenderer.ax" (
    echo [ERROR] AribCaptionRenderer.ax not found in %DIR%
    pause
    exit /b 1
)

echo Registering AribTsSplitter.ax...
regsvr32 /s "%DIR%AribTsSplitter.ax"
if errorlevel 1 (
    echo [ERROR] Failed to register AribTsSplitter.ax
    pause
    exit /b 1
)

echo Registering AribCaptionRenderer.ax...
regsvr32 /s "%DIR%AribCaptionRenderer.ax"
if errorlevel 1 (
    echo [ERROR] Failed to register AribCaptionRenderer.ax
    pause
    exit /b 1
)

echo.
echo [OK] Registered both DirectShow filters:
echo   - Arib TS Splitter
echo   - Arib Caption Renderer
echo.
echo Next step in MPC-BE:
echo   Options - External Filters - Add Filter:
echo   Add both filters above and set them to "Prefer".
echo.
pause
exit /b 0
