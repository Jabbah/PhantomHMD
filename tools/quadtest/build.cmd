@echo off
rem Builds quadtest.exe into bin\ with the OpenXR headers and loader from external\.
setlocal
if defined VSCMD_VER goto build
rem Visual Studio 2022 (any edition, or the Build Tools) with the C++ workload.
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "VSINSTALL="
"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath > "%TEMP%\quadtest-vs.txt"
set /p VSINSTALL=<"%TEMP%\quadtest-vs.txt"
del "%TEMP%\quadtest-vs.txt"
if not defined VSINSTALL echo Visual Studio with the C++ tools was not found. & exit /b 1
rem vcvars64.bat looks for vswhere.exe on the PATH.
set "PATH=%PATH%;%ProgramFiles(x86)%\Microsoft Visual Studio\Installer"
call "%VSINSTALL%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
:build
cd /d "%~dp0"
set EXT=..\..\external
if not exist bin mkdir bin
cl /nologo /EHsc /O2 /W4 /std:c++17 /Fo"bin\\" /Fe"bin\quadtest.exe" /I"%EXT%\OpenXR-SDK\include" quadtest.cpp ^
  /link "%EXT%\OpenXR-Loader\lib\x64\openxr_loader.lib" d3d12.lib dxgi.lib d3dcompiler.lib user32.lib gdi32.lib || exit /b 1
copy /y "%EXT%\OpenXR-Loader\bin\x64\openxr_loader.dll" bin\ >nul
