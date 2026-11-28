@echo off
setlocal
cd /d "%~dp0"
if not defined VCToolsInstallDir (
    for /f "usebackq delims=" %%I in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
        call "%%I\VC\Auxiliary\Build\vcvars64.bat"
    )
)
where cl >nul 2>&1 || exit /b 1
if not exist build mkdir build
pushd build
cl /nologo /std:c++20 /utf-8 /W4 /EHsc /O2 /MT /DNOMINMAX /DUNICODE /D_UNICODE /I"..\..\resources\rime\include" /DPINYIN_TEST ..\src\engine.cpp ..\src\split.cpp ..\src\shuangpin.cpp ..\src\rime_backend.cpp ..\src\smoke.cpp /Fe:smoke.exe advapi32.lib ole32.lib shell32.lib uuid.lib || exit /b 1
cl /nologo /std:c++20 /utf-8 /W4 /EHsc /O2 /MT /DNOMINMAX /DUNICODE /D_UNICODE /I"..\..\resources\rime\include" /LD ..\src\engine.cpp ..\src\split.cpp ..\src\shuangpin.cpp ..\src\rime_backend.cpp ..\src\tsf.cpp ..\src\candidate_popup.cpp ..\src\candidate_skin.cpp ..\src\ink_scene.cpp /Fe:LocalPinyin.dll advapi32.lib user32.lib gdi32.lib msimg32.lib d2d1.lib windowscodecs.lib crypt32.lib ole32.lib shell32.lib uuid.lib /link /DEF:..\src\tsf.def || exit /b 1

if not exist "..\..\resources\rime\runtime\rime.dll" exit /b 1
robocopy "..\..\resources\rime\runtime" "." /E /NFL /NDL /NJH /NJS /NC /NS >nul
if errorlevel 8 exit /b 1
smoke.exe --tsf || exit /b 1
smoke.exe --rime || exit /b 1
popd
call "%~dp0..\settings\settings.cmd" || exit /b 1
