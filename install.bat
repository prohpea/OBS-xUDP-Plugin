@echo off
setlocal EnableExtensions
title OBS xUDP Plugin Installer v3.0

:: Verify ZIP was extracted before running (prevent running inside Explorer ZIP preview)
if not exist "%~dp0install.ps1" (
    echo [ERROR] install.ps1 was not found next to install.bat!
    echo Please EXTRACT ALL files from the ZIP archive to a folder before running install.bat.
    pause
    exit /b 1
)

cd /d "%~dp0"
echo ========================================================
echo   INSTALLING OBS xUDP PLUGIN (v3.0)
echo ========================================================
echo.

:: Remove Mark of the Web (Zone.Identifier) from GitHub ZIP files
set "VELONET_DIR=%~dp0"
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -Command "Get-ChildItem -LiteralPath $env:VELONET_DIR -Recurse -File | Unblock-File -ErrorAction SilentlyContinue" >nul 2>&1

:: Forward raw %* directly to powershell -File (avoids cmd set-quoting breakage on & in paths)
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File "%~dp0install.ps1" -ElevateIfNeeded %*
set "EXIT_CODE=%ERRORLEVEL%"

:: Pause only when invoked interactively with no CLI arguments and not already paused in an elevated window
if "%~1"=="" (
    net session >nul 2>&1
    if not errorlevel 1 (
        echo.
        pause
    ) else if not "%EXIT_CODE%"=="0" (
        echo.
        pause
    )
)
exit /b %EXIT_CODE%
