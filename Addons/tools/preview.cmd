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
cl /nologo /std:c++20 /utf-8 /W4 /EHsc /O2 /MT /DNOMINMAX /DUNICODE /D_UNICODE /I"..\..\App\src" /I"..\..\resources\rime\include" ..\..\App\src\candidate_popup.cpp ..\..\App\src\render_cpu.cpp ..\..\App\src\render_gpu.cpp ..\..\App\src\render_d2d.cpp ..\..\App\src\crash_log.cpp ..\..\App\src\fx\fx_expr.cpp ..\..\App\src\fx\fx_json.cpp ..\..\App\src\fx\fx_runtime.cpp ..\..\App\src\fx\fx_paint.cpp ..\..\App\src\fx\fx_presets.cpp ..\..\App\src\candidate_skin.cpp ..\..\App\src\ink_scene.cpp ..\..\App\src\wine_scene.cpp ..\..\App\src\engine.cpp ..\..\App\src\split.cpp ..\..\App\src\shuangpin.cpp ..\..\App\src\rime_backend.cpp ..\..\App\src\char_lm.cpp preview.cpp /Fe:out\preview.exe /Fo:out\ user32.lib gdi32.lib msimg32.lib d2d1.lib dwrite.lib windowscodecs.lib ole32.lib shell32.lib advapi32.lib crypt32.lib
if errorlevel 1 exit /b 1
