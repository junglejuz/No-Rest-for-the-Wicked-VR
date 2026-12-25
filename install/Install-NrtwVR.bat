@echo off
setlocal
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0Install-NrtwVR.ps1" %*
echo.
pause
