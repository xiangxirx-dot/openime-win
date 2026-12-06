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
cl /nologo /std:c++20 /utf-8 /W4 /EHsc /O2 /MT /DNOMINMAX /DUNICODE /D_UNICODE /I"..\..\App\src" ..\..\App\src\wine_scene.cpp wine_shot.cpp /Fe:out\wine_shot.exe /Fo:out\ user32.lib gdi32.lib d2d1.lib ole32.lib advapi32.lib
if errorlevel 1 exit /b 1
