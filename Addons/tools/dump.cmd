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
cl /nologo /std:c++20 /utf-8 /O2 /MT /DNOMINMAX /DUNICODE /D_UNICODE /I"..\..\resources\rime\include" dump.cpp ..\..\App\src\engine.cpp ..\..\App\src\split.cpp ..\..\App\src\shuangpin.cpp ..\..\App\src\rime_backend.cpp ..\..\App\src\char_lm.cpp /Fe:out\dump.exe advapi32.lib ole32.lib shell32.lib uuid.lib || exit /b 1
rem 词库和 rime 运行时都从 App\build 借，保证看到的就是输入法当前用的那份数据
copy /y "..\..\App\build\rime.dll" "out\rime.dll" >nul
if exist "out\rime-data" rmdir /s /q "out\rime-data"
xcopy /e /i /q /y "..\..\App\build\rime-data" "out\rime-data" >nul
echo dump built
copy /y "%~dp0..\..\App\data\base-phrases.txt" "%~dp0out\base-phrases.txt" >nul
