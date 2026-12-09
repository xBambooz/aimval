@echo off
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\release\release-live.ps1" %*
set result=%errorlevel%
pause
exit /b %result%
