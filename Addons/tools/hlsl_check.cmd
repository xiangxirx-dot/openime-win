@echo off
setlocal
cd /d "%~dp0"
if not defined VCToolsInstallDir (
    for /f "usebackq delims=" %%I in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
        call "%%I\VC\Auxiliary\Build\vcvars64.bat"
    )
)
where cl >nul 2>&1 || exit /b 1
if not exist out mkdir out
cl /nologo /std:c++20 /utf-8 /W4 /EHsc /O2 /MT /DNOMINMAX /DUNICODE /D_UNICODE hlsl_check.cpp ..\..\App\src\fx\fx_expr.cpp /Fo:out\ /Fe:out\hlsl_check.exe d3d11.lib d3dcompiler.lib || exit /b 1
out\hlsl_check.exe
