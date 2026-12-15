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
cl /nologo /std:c++20 /utf-8 /W4 /EHsc /O2 /MT /DNOMINMAX /DUNICODE /D_UNICODE /I"..\..\resources\rime\include" /DPINYIN_TEST ..\src\engine.cpp ..\src\split.cpp ..\src\shuangpin.cpp ..\src\rime_backend.cpp ..\src\char_lm.cpp ..\src\smoke.cpp /Fe:smoke.exe advapi32.lib ole32.lib shell32.lib uuid.lib || exit /b 1
rem 皮肤效果运行时（表达式 / JSON / 事件时间轴）的单元测试 + 1 秒模糊测试，平台无关，macOS CI 也跑同一份
cl /nologo /std:c++20 /utf-8 /W4 /EHsc /O2 /MT /DNOMINMAX ..\src\fx\fx_expr.cpp ..\src\fx\fx_json.cpp ..\src\fx\fx_runtime.cpp ..\src\fx\fx_paint.cpp ..\src\fx\fx_presets.cpp ..\src\fx\fx_test.cpp /Fe:fx_test.exe || exit /b 1
.\fx_test.exe --fuzz 1 >fx_test.log || (type fx_test.log & exit /b 1)
rc /nologo /fo OpenIME.res ..\src\openime.rc || exit /b 1
cl /nologo /std:c++20 /utf-8 /W4 /EHsc /O2 /MT /DNOMINMAX /DUNICODE /D_UNICODE /I"..\..\resources\rime\include" /LD ..\src\engine.cpp ..\src\split.cpp ..\src\shuangpin.cpp ..\src\rime_backend.cpp ..\src\char_lm.cpp ..\src\tsf.cpp ..\src\candidate_popup.cpp ..\src\render_cpu.cpp ..\src\render_gpu.cpp ..\src\render_d2d.cpp ..\src\fx\fx_expr.cpp ..\src\fx\fx_json.cpp ..\src\fx\fx_runtime.cpp ..\src\fx\fx_paint.cpp ..\src\fx\fx_presets.cpp ..\src\candidate_skin.cpp ..\src\ink_scene.cpp ..\src\wine_scene.cpp ..\src\gpu_stars.cpp ..\src\crash_log.cpp OpenIME.res /Zi /Fe:LocalPinyin.dll advapi32.lib user32.lib gdi32.lib msimg32.lib d2d1.lib dwrite.lib windowscodecs.lib crypt32.lib ole32.lib oleaut32.lib shell32.lib uuid.lib /link /DEF:..\src\tsf.def /DEBUG /OPT:REF /OPT:ICF /PDBALTPATH:%%_PDB%% || exit /b 1

if not exist "..\..\resources\rime\runtime\rime.dll" exit /b 1
robocopy "..\..\resources\rime\runtime" "." /E /NFL /NDL /NJH /NJS /NC /NS >nul
copy /y "%~dp0data\base-phrases.txt" "%~dp0build\base-phrases.txt" >nul
if errorlevel 8 exit /b 1
rem the prebuilt rime deployment in rime-data\build must match the dictionary, or the installer ships stale bins
where python >nul 2>&1
if not errorlevel 1 (
    python "%~dp0..\Addons\tools\check_bins.py" --quiet
    if errorlevel 2 (
        echo.
        echo [error] rime-data\build is out of sync with the dictionary
        echo         fix: python Addons\tools\check_bins.py --refresh
        exit /b 1
    )
)
rem smoke test writes real commits; keep it away from the user phrase file
set "OPENIME_PHRASES=%TEMP%\openime_smoke_phrases.txt"
if exist "%OPENIME_PHRASES%" del /q "%OPENIME_PHRASES%"
.\smoke.exe --tsf || exit /b 1
.\smoke.exe --rime || exit /b 1
rem 候选排序回归语料：钉住哪些输入的首位不许动，改排序规则先跑这个
if exist "..\tests\corpus.txt" .\smoke.exe --corpus "..\tests\corpus.txt" || exit /b 1
popd
if /I "%~1"=="--reload" goto publish_reload
call "%~dp0..\settings\settings.cmd" || exit /b 1
rem CI 机器上没有注册输入法，部署无处可去；只构建和测试
if defined GITHUB_ACTIONS exit /b 0
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0deploy.ps1" || exit /b 1
exit /b 0

:publish_reload
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0publish-reload.ps1"
exit /b %errorlevel%
