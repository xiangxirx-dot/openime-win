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
cl /nologo /std:c++20 /utf-8 /O2 /MT /DNOMINMAX /DUNICODE /D_UNICODE /I"..\..\resources\rime\include" dump.cpp ..\..\App\src\engine.cpp ..\..\App\src\split.cpp ..\..\App\src\shuangpin.cpp ..\..\App\src\rime_backend.cpp /Fe:out\dump.exe advapi32.lib ole32.lib shell32.lib uuid.lib || exit /b 1
echo dump built
