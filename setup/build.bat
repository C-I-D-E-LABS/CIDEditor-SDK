@echo off
rem Builds CIDE-DevSetup.exe with Visual Studio's C++ compiler. Output: CIDEditor-SDK\out\CIDE-DevSetup.exe
setlocal
cd /d "%~dp0"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
if not defined VS (echo Visual Studio C++ build tools not found & exit /b 1)
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul
set "OUT=..\out"
if not exist "%OUT%\obj" mkdir "%OUT%\obj"
rc /nologo /fo "%OUT%\obj\devsetup.res" devsetup.rc || exit /b 1
cl /nologo /O2 /MT /EHsc /std:c++17 /utf-8 /DUNICODE /D_UNICODE /Fo"%OUT%\obj\\" /Fe"%OUT%\CIDE-DevSetup.exe" main.cpp imgui\imgui.cpp imgui\imgui_draw.cpp imgui\imgui_tables.cpp imgui\imgui_widgets.cpp imgui\imgui_impl_win32.cpp imgui\imgui_impl_dx11.cpp "%OUT%\obj\devsetup.res" /link /SUBSYSTEM:WINDOWS d3d11.lib d3dcompiler.lib dxgi.lib user32.lib gdi32.lib shell32.lib ole32.lib advapi32.lib urlmon.lib bcrypt.lib dwmapi.lib || exit /b 1
echo Built %OUT%\CIDE-DevSetup.exe
