@echo off
rem Builds the Steam Deck (Linux) version in WSL: out\steamdeck\TokyoMewMew and TokyoMewMew-SteamDeck.tar.gz.
rem Needs WSL with Ubuntu 22.04 (wsl --install -d Ubuntu-22.04) and Setup run first. See tools\steamdeck\README.txt.
setlocal
cd /d "%~dp0"
wsl.exe -d Ubuntu-22.04 -u root true >nul 2>nul || goto no_wsl
for /f "usebackq delims=" %%p in (`wsl.exe -d Ubuntu-22.04 -u root wslpath -a "%~dp0tools\steamdeck\build.sh"`) do set "SCRIPT=%%p"
wsl.exe -d Ubuntu-22.04 -u root bash "%SCRIPT%"
if errorlevel 1 (
    echo.
    echo The Steam Deck version did not build. The messages above say why.
    pause
    exit /b 1
)
exit /b 0

:no_wsl
echo This needs Ubuntu 22.04 in WSL. In a terminal: wsl --install -d Ubuntu-22.04
pause
exit /b 1
