@echo off
setlocal
rem Builds the Debug ui_editor that run_windows.bat starts.

call "%~dp0..\..\..\scripts\build.bat" Debug ui_editor
set "RESULT=%errorlevel%"
pause
exit /b %RESULT%
