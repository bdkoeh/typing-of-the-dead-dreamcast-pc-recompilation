@echo off
rem Builds bin\totd.exe. Needs Visual Studio 2022 or newer (or the Build Tools) with the
rem "Desktop development with C++" workload, which includes CMake and Ninja.
setlocal
cd /d "%~dp0"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
  echo Visual Studio Build Tools were not found. Install them with the C++ workload.
  exit /b 1
)
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR (
  echo No Visual Studio installation with the C++ compiler was found.
  exit /b 1
)
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
where cmake >nul 2>nul || (echo cmake was not found. Add the "C++ CMake tools" component, or: pip install cmake ninja & exit /b 1)
where ninja >nul 2>nul || (echo ninja was not found. Add the "C++ CMake tools" component, or: pip install cmake ninja & exit /b 1)
if not exist src\game\dispatch_table.c (
  echo The recompiled game code is missing. Run: python tools\setup.py ^<folder with your .gdi^>
  exit /b 1
)
findstr /c:"func_8C05B114_orig" include\game\game_functions.h >nul 2>nul || (
  echo The game code was recompiled by an older version of this port. Run: python tools\setup.py --only recompile
  exit /b 1
)
rem Wrappers added since the game code was recompiled (a quick patch, no recompile needed).
findstr /c:"func_8C0525EA_orig" include\game\game_functions.h >nul 2>nul || (
  python tools\instrument.py || (echo Could not update the recompiled game code. Run: python tools\setup.py --only recompile & exit /b 1)
)
if "%ABI_CHECK%"=="" set ABI_CHECK=OFF
cmake -S . -B build\cmake -G Ninja -DCMAKE_BUILD_TYPE=Release -DABI_CHECK=%ABI_CHECK% %* || exit /b 1
cmake --build build\cmake || exit /b 1
if not exist bin mkdir bin
copy /y build\cmake\totd.exe bin\totd.exe >nul || exit /b 1
echo Built bin\totd.exe
