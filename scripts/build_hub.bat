@echo off
setlocal
rem Builds the hub and the editor it opens projects in, into build\dll.

call "%~dp0build.bat" RelWithDebInfo "monster_hub,monster_editor" -Shared
set "RESULT=%errorlevel%"
pause
exit /b %RESULT%
