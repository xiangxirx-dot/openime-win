; Build App/build.cmd first, then compile with Inno Setup 6.4 or newer.
#define Service "D82DB557-F1DE-4FAD-9EB9-EC300FFC059A"
[Setup]
AppId=OpenIME.Pinyin.Windows.x64
AppName=OpenIME 拼音
AppVersion=0.2.0
VersionInfoVersion=0.2.0.0
AppPublisher=OpenIME
AppPublisherURL=https://github.com/xiangxirx-dot/openime-win
ArchitecturesAllowed=x64os
ArchitecturesInstallIn64BitMode=x64os
; 候选框的显卡渲染（DirectComposition、D3D11.1 交换链）要 Windows 10 以上。
MinVersion=10.0
#ifdef PerUser
; 用户级安装：不弹 UAC、不写 HKLM、目录落在 %LOCALAPPDATA%，用来验证安装链路。
PrivilegesRequired=lowest
DefaultDirName={localappdata}\OpenIME
#else
PrivilegesRequired=admin
DefaultDirName={autopf}\\OpenIME
#endif
DisableDirPage=yes
; 升级时老 DLL 往往还被记事本/浏览器/搜索宿主占用，关掉自动关程序：
; 让 Inno 走 restartreplace 排进重启队列，而不是直接 "unable to close all applications" 中止安装。
CloseApplications=no
RestartApplications=no
DisableProgramGroupPage=yes
DisableWelcomePage=no
DisableReadyPage=yes
DisableFinishedPage=no
WizardStyle=modern
OutputDir=..\App\build\installer
#ifdef PerUser
OutputBaseFilename=OpenIME-Setup-x64-peruser
#else
OutputBaseFilename=OpenIME-Setup-x64
#endif
UninstallDisplayIcon={app}\LocalPinyin.dll,0
Compression=lzma2
SolidCompression=yes
SetupLogging=yes

[Messages]
SetupWindowTitle=安装 %1
WelcomeLabel1=安装 OpenIME 拼音
WelcomeLabel2=安装后按 Win + 空格选择「OpenIME 拼音」。离线词库和动态皮肤将一并安装。
ButtonNext=下一步(&N) >
ButtonInstall=安装(&I)
ButtonFinish=完成(&F)
ButtonCancel=取消
FinishedHeadingLabel=OpenIME 拼音已安装
FinishedLabel=按 Win + 空格选择「OpenIME 拼音」，然后输入拼音。你可以从开始菜单打开「OpenIME 设置」，切换皮肤或导入词表。

[Files]
Source: "..\App\build\rime.dll"; DestDir: "{app}"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "..\settings\OpenIMESettings.exe"; DestDir: "{app}\settings"; Flags: ignoreversion
Source: "..\skins\*.openime-skin"; DestDir: "{app}\skins"; Flags: ignoreversion
Source: "..\resources\rime\runtime\rime-data\*.yaml"; DestDir: "{app}\rime-data"; Excludes: "*.bak-*"; Flags: ignoreversion
; 预编译好的 *.bin：rime_backend.cpp 把 prebuilt_data_dir 指到 {app}\rime-data\build，
; 带上它们，首次激活就不用现场编译 21 万词的词典（实测省下 8 秒）。
Source: "..\App\build\rime-data\build\*"; DestDir: "{app}\rime-data\build"; Flags: ignoreversion recursesubdirs
Source: "..\resources\rime\runtime\rime-data\*.txt"; DestDir: "{app}\rime-data"; Flags: ignoreversion
Source: "..\resources\rime\runtime\rime-data\openime_lm.bin"; DestDir: "{app}\rime-data"; Flags: ignoreversion
Source: "..\App\data\base-phrases.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\resources\rime\runtime\rime-data\opencc\*"; DestDir: "{app}\rime-data\opencc"; Flags: ignoreversion
Source: "..\LICENSE"; DestDir: "{app}\licenses"; Flags: ignoreversion
Source: "..\THIRD-PARTY-NOTICES.md"; DestDir: "{app}\licenses"; Flags: ignoreversion
Source: "..\resources\rime\runtime\LICENSE-librime.txt"; DestDir: "{app}\licenses"; Flags: ignoreversion
Source: "..\LICENSE-MIT"; DestDir: "{app}\licenses"; Flags: ignoreversion
Source: "..\TRADEMARK.md"; DestDir: "{app}\licenses"; Flags: ignoreversion
#ifdef PerUser
; 普通用户跑 regsvr32 写不了 HKCR（0x5 拒绝访问），COM 注册靠上面 [Registry] 里的 HKCU 项。
Source: "..\App\build\LocalPinyin.dll"; DestDir: "{app}"; Flags: ignoreversion restartreplace uninsrestartdelete
#else
Source: "..\App\build\LocalPinyin.dll"; DestDir: "{app}"; Flags: ignoreversion restartreplace uninsrestartdelete
#endif

[Registry]
; The development DLL also registers a per-user COM class. Supply a machine
; class so activation works when a different administrator approves the UAC prompt.
#ifdef PerUser
Root: HKCU; Subkey: "Software\Classes\CLSID\{{{#Service}}\InprocServer32"; ValueType: string; ValueData: "{app}\LocalPinyin.dll"; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\Classes\CLSID\{{{#Service}}\InprocServer32"; ValueType: string; ValueName: "ThreadingModel"; ValueData: "Apartment"
#else
Root: HKLM64; Subkey: "Software\Classes\CLSID\{{{#Service}}\InprocServer32"; ValueType: string; ValueData: "{app}\LocalPinyin.dll"; Flags: uninsdeletekey
Root: HKLM64; Subkey: "Software\Classes\CLSID\{{{#Service}}\InprocServer32"; ValueType: string; ValueName: "ThreadingModel"; ValueData: "Apartment"
#endif
; CTF 的 TIP 项由注册函数写入，卸载时也由它们清理最稳；但实测 DllUnregisterServer
; 有机会失败（DLL 正被宿主加载），所以这里再让 Inno 显式删一遍。
Root: HKLM64; Subkey: "Software\Microsoft\CTF\TIP\{{{#Service}}"; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\Microsoft\CTF\TIP\{{{#Service}}"; Flags: uninsdeletekey

[Icons]
Name: "{commonprograms}\OpenIME 设置"; Filename: "{app}\settings\OpenIMESettings.exe"

[Code]
// 注册交给 64 位的设置程序（--register / --unregister）：setup 本身是 32 位进程，在进程里加载
// 64 位的 LocalPinyin.dll 必然失败；regsvr32 又是 requireAdministrator + autoElevate，会多一次 UAC。
function RunSettings(const Switch: String): Boolean;
var
  ResultCode: Integer;
begin
  Result := Exec(ExpandConstant('{app}\settings\OpenIMESettings.exe'), Switch, '', SW_HIDE,
    ewWaitUntilTerminated, ResultCode) and (ResultCode = 0);
  if not Result then
    Log(Format('OpenIMESettings.exe %s 失败（退出码 %d）', [Switch, ResultCode]));
end;

const
  TipProfileKey = 'Software\Microsoft\CTF\TIP\{#Service}\LanguageProfile\0x00000804\{9CC05222-FB72-425E-9002-AE6ACDAF94F6}';

function TipRegistered(): Boolean;
begin
  Result := RegKeyExists(HKLM64, TipProfileKey) or RegKeyExists(HKEY_CURRENT_USER, TipProfileKey);
end;

// 「注册过」不等于「当前用户能用」：卸载会把语言列表里的条目摘掉，但 TIP 键可能还在，
// 这时再装一次必须重新走 --enable-profile，否则新用户的语言列表里根本没这一项。
function ProfileEnabled(): Boolean;
var
  Value: Cardinal;
begin
  Result := False;
  if RegQueryDWordValue(HKEY_CURRENT_USER, TipProfileKey, 'Enable', Value) then
    Result := Value = 1;
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  ResultCode: Integer;
begin
  if CurStep <> ssPostInstall then exit;
  if not RunSettings('--register') then
    Log('DllRegisterServer 没跑通，输入法可能不会出现在语言列表里');
  // TIP 已经在这台机器上注册过（重装、升级都是这种情况）时只改当前用户的 Enable 值。
  // 这时候再调 --enable-profile 会卡在 InstallLayoutOrTip 里，安装程序就永远不返回。
  if TipRegistered() and ProfileEnabled() then begin
    RegWriteDWordValue(HKEY_CURRENT_USER, TipProfileKey, 'Enable', 1);
    exit;
  end;
  if not ExecAsOriginalUser(ExpandConstant('{app}\settings\OpenIMESettings.exe'),
      '--enable-profile', '', SW_HIDE, ewWaitUntilTerminated, ResultCode) or (ResultCode <> 0) then
    SuppressibleMsgBox('Windows 未能启用当前用户的输入法。请在开始菜单打开「OpenIME 设置」的安装目录，运行 OpenIMESettings.exe --enable-profile，或在 Windows 的中文语言选项中添加 OpenIME 拼音。', mbInformation, MB_OK, IDOK);
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  Exe: String;
  ResultCode: Integer;
begin
  if CurUninstallStep <> usUninstall then exit;
  // 先把输入法从语言列表里摘掉（--disable-profile 走 InstallLayoutOrTip，参数解析修好之后
  // 是毫秒级返回；之前它被当成「打开设置面板」，会让卸载卡住）。
  Exe := ExpandConstant('{app}\settings\OpenIMESettings.exe');
  if FileExists(Exe) then
    Exec(Exe, '--disable-profile', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
  if not RunSettings('--unregister') then
    Log('DllUnregisterServer 没跑通，类注册可能残留');
  // 兜底：就算上面那步失败，也要把当前用户这条关掉。
  if RegKeyExists(HKEY_CURRENT_USER, TipProfileKey) then
    RegWriteDWordValue(HKEY_CURRENT_USER, TipProfileKey, 'Enable', 0);
end;
