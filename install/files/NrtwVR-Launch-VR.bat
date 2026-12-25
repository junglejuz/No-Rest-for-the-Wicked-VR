@echo off
setlocal
rem No Rest for the Wicked VR: starts the game on Direct3D 11, which the VR mod needs (by itself the game picks Direct3D 12).
rem Start your headset software first. To play flat, start the game from Steam as usual: the mod then stays off.
cd /d "%~dp0"
set "STEAMEXE="
echo "%~dp0" | "%SystemRoot%\System32\find.exe" /i "\steamapps\common\" >nul
if not errorlevel 1 for /f "tokens=2,*" %%A in ('reg query "HKCU\Software\Valve\Steam" /v SteamExe 2^>nul') do set "STEAMEXE=%%B"
if defined STEAMEXE if exist "%STEAMEXE%" (
    start "" "%STEAMEXE%" -applaunch 1371980 -force-d3d11 %*
    exit /b
)
start "" "%~dp0NoRestForTheWicked.exe" -force-d3d11 %*
