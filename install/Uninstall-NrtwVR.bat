@echo off
setlocal
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0Uninstall-NrtwVR.ps1" %*
echo.
pause
if not exist "%~dp0Uninstall-NrtwVR.ps1" (
    (goto) 2>nul & del "%~f0"
)
