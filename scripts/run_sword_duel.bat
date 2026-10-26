@echo off
setlocal enableextensions

rem Builds and launches the sword duel (OpenGL renderer).
rem Usage: scripts\run_sword_duel.bat [Debug|RelWithDebInfo|Release]

set "BUILD_TYPE=%~1"
if "%BUILD_TYPE%"=="" set "BUILD_TYPE=RelWithDebInfo"

cd /d "%~dp0\.."

cmake -S . -B build_gl -G "Visual Studio 17 2022" -DCMAKE_POLICY_VERSION_MINIMUM=3.5
if errorlevel 1 (
    echo ERROR: CMake configuration failed.
    exit /b 1
)

cmake --build build_gl --config %BUILD_TYPE% --target sword_duel --parallel
if errorlevel 1 (
    echo ERROR: Build failed.
    exit /b 1
)

rem The game loads assets/ relative to the working directory.
cd /d build_gl\apps\sword_duel
start "" "%BUILD_TYPE%\sword_duel.exe"
exit /b 0
