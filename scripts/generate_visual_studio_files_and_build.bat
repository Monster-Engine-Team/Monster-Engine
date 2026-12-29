@echo off
setlocal
rem Builds animation_test in Debug and starts it. The solution is build\SimpleEngineProject.sln.

cd /d "%~dp0.."
call scripts\build.bat Debug animation_test
if errorlevel 1 (
    pause
    exit /b 1
)
start "" "build\apps\animation_test\Debug\animation_test.exe"
