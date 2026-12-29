@echo off
setlocal
rem Runs build.ps1: scripts\build.bat [config] [target] [-Shared]. Without them, BUILD_TYPE and BUILD_TARGET.

if not "%~1"=="" set "BUILD_TYPE=%~1"
if not "%~2"=="" set "BUILD_TARGET=%~2"
if not defined BUILD_TYPE set "BUILD_TYPE=RelWithDebInfo"
if not defined BUILD_TARGET set "BUILD_TARGET=third_person_game"
if /i "%BUILD_TARGET%"=="animation" set "BUILD_TARGET=animation_test"
if /i "%BUILD_TARGET%"=="anim_test" set "BUILD_TARGET=animation_test"

if "%~1"=="/?" goto :usage
if /i "%~1"=="-h" goto :usage
if /i "%~1"=="--help" goto :usage

where pwsh >nul 2>&1
if errorlevel 1 (
    echo PowerShell 7 was not found. Install it with: winget install Microsoft.PowerShell
    exit /b 1
)
pwsh -NoProfile -ExecutionPolicy Bypass -File "%~dp0build.ps1" -Config "%BUILD_TYPE%" -Target "%BUILD_TARGET%" %~3
exit /b %errorlevel%

:usage
echo Usage: scripts\build.bat [config] [target] [-Shared]
echo   scripts\build.bat
echo   scripts\build.bat Debug animation_test
echo   scripts\build.bat RelWithDebInfo all
exit /b 0
