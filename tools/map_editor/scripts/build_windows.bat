@echo off
setlocal
rem Builds the Debug map_editor that run_windows.bat starts.

call "%~dp0..\..\..\scripts\build.bat" Debug map_editor
set "RESULT=%errorlevel%"
pause
exit /b %RESULT%
