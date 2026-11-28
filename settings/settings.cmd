@echo off
setlocal
rem OpenIME settings panel: Win32 + Direct2D + DirectWrite only. The input method
rem shares nothing with it, so the panel starts without rime and cannot be taken
rem down by a bad skin file.
cd /d "%~dp0"
if not defined VCToolsInstallDir (
    for /f "usebackq delims=" %%I in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
        call "%%I\VC\Auxiliary\Build\vcvars64.bat"
    )
)
where cl >nul 2>&1 || exit /b 1
cl /nologo /std:c++20 /utf-8 /W4 /EHsc /O2 /MT /DNOMINMAX /DUNICODE /D_UNICODE /DWINVER=0x0A00 /D_WIN32_WINNT=0x0A00 ^
   settings.cpp ..\App\src\shuangpin.cpp /I..\App\src /Fe:OpenIMESettings.exe ^
   /link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED /MANIFESTINPUT:settings.manifest /MANIFESTUAC:"level='asInvoker' uiAccess='false'" advapi32.lib user32.lib gdi32.lib d2d1.lib dwrite.lib dwmapi.lib shell32.lib ole32.lib uuid.lib comdlg32.lib || exit /b 1
echo settings panel ok
