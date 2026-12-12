@echo off
setlocal
cd /d "%~dp0"
if not defined AIMVAL_STATE set "AIMVAL_STATE=%LOCALAPPDATA%\AimVal\Server"
"%~dp0node.exe" services\hosting\main.mjs --gui
if errorlevel 1 pause
