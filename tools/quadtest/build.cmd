@echo off
rem Builds quadtest.exe into bin\ with the OpenXR headers and loader from external\.
setlocal
set VCVARS="C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
if not defined VSCMD_VER call %VCVARS% >nul || exit /b 1
cd /d "%~dp0"
set EXT=..\..\external
if not exist bin mkdir bin
cl /nologo /EHsc /O2 /W4 /std:c++17 /Fo"bin\\" /Fe"bin\quadtest.exe" /I"%EXT%\OpenXR-SDK\include" quadtest.cpp ^
  /link "%EXT%\OpenXR-Loader\lib\x64\openxr_loader.lib" d3d12.lib dxgi.lib d3dcompiler.lib user32.lib gdi32.lib || exit /b 1
copy /y "%EXT%\OpenXR-Loader\bin\x64\openxr_loader.dll" bin\ >nul
