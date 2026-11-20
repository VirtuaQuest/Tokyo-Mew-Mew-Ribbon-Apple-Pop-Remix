@echo off
rem Builds Setup with the Visual Studio C++ tools and opens it. Setup does the rest. Nothing is downloaded.
rem   Setup.bat                       the window
rem   Setup.bat --prepare --game X    the whole build without a window
setlocal
cd /d "%~dp0"

set "INSTALLER=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer"
if not exist "%INSTALLER%\vswhere.exe" goto no_tools
set "PATH=%INSTALLER%;%PATH%"

set "VS="
for /f "usebackq delims=" %%i in (`vswhere -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -latest -property installationPath`) do set "VS=%%i"
for /f "usebackq delims=" %%i in (`vswhere -products * -version "[17.0,18.0)" -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -latest -property installationPath`) do set "VS=%%i"
if not defined VS goto no_tools

if not exist out\setup mkdir out\setup
if exist out\setup\MewSetup.exe tasklist /fi "imagename eq MewSetup.exe" 2>nul | find /i "MewSetup.exe" >nul && goto open

call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul
echo Building Setup...
cl /nologo /std:c++20 /EHsc /O2 /MT /utf-8 /DUNICODE /D_UNICODE /DNOMINMAX /DWIN32_LEAN_AND_MEAN /Iui /Fo:out\setup\ /Fe:out\setup\MewSetup.exe setup\main.cpp ui\theme.cpp common\disc.cpp /link /subsystem:windows user32.lib gdi32.lib comctl32.lib comdlg32.lib ole32.lib shell32.lib gdiplus.lib msimg32.lib >out\setup\setup_build.log
if errorlevel 1 (
    type out\setup\setup_build.log
    echo.
    echo Setup did not build. The messages above say why.
    pause
    exit /b 1
)

:open
if "%~1"=="--prepare" (
    out\setup\MewSetup.exe %*
    exit /b %errorlevel%
)
start "" out\setup\MewSetup.exe %*
exit /b 0

:no_tools
echo This needs the C++ tools of Visual Studio: "Desktop development with C++" in
echo Visual Studio Community or Build Tools 2022, from Microsoft. Install those, then run this again.
pause
exit /b 1
