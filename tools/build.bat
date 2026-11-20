@echo off
rem Usage: tools\build.bat [target...]   (MewMew, MewMewCli, MewLauncher, psxrecomp; everything when omitted)
rem Configures out\build on first use: Ninja, clang-cl when there is one (it compiles the recompiled code much faster), Release.
rem Later runs configure again, which is quick and picks up recompiled code made since the last build.
setlocal
set "PATH=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer;%PATH%"
set "VSROOT="
for /f "usebackq delims=" %%i in (`vswhere.exe -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSROOT=%%i"
for /f "usebackq delims=" %%i in (`vswhere.exe -latest -products * -version "[17.0,18.0)" -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSROOT=%%i"
if not defined VSROOT echo Visual Studio with its C++ tools wasn't found.& exit /b 1
call "%VSROOT%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set "COMPILER=cl"
where clang-cl >nul 2>nul && set "COMPILER=clang-cl"
if exist "%ProgramFiles%\LLVM\bin\clang-cl.exe" set "PATH=%ProgramFiles%\LLVM\bin;%PATH%" & set "COMPILER=clang-cl"
cd /d "%~dp0.."
if exist out\build\build.ninja goto configured
cmake -S . -B out\build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=%COMPILER% -DCMAKE_CXX_COMPILER=%COMPILER% || exit /b 1
goto build
:configured
cmake -S . -B out\build >nul || exit /b 1
:build
if "%~1"=="" (cmake --build out\build) else (cmake --build out\build --target %*)
