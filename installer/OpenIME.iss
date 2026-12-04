; Build App/build.cmd first, then compile with Inno Setup 6.4 or newer.
#define Service "D82DB557-F1DE-4FAD-9EB9-EC300FFC059A"
[Setup]
AppId=OpenIME.Pinyin.Windows.x64
AppName=OpenIME 拼音
AppVersion=0.1.2
AppPublisher=OpenIME
AppPublisherURL=https://github.com/xiangxirx-dot/openime-win
DefaultDirName={autopf}\OpenIME
ArchitecturesAllowed=x64os
ArchitecturesInstallIn64BitMode=x64os
PrivilegesRequired=admin
DisableDirPage=yes
DisableProgramGroupPage=yes
DisableWelcomePage=no
DisableReadyPage=yes
DisableFinishedPage=no
WizardStyle=modern
OutputDir=..\App\build\installer
OutputBaseFilename=OpenIME-Setup-x64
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
Source: "..\resources\rime\runtime\rime-data\*.yaml"; DestDir: "{app}\rime-data"; Flags: ignoreversion
Source: "..\resources\rime\runtime\rime-data\*.txt"; DestDir: "{app}\rime-data"; Flags: ignoreversion
Source: "..\resources\rime\runtime\rime-data\openime_lm.bin"; DestDir: "{app}\rime-data"; Flags: ignoreversion
Source: "..\App\data\base-phrases.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\resources\rime\runtime\rime-data\opencc\*"; DestDir: "{app}\rime-data\opencc"; Flags: ignoreversion
Source: "..\LICENSE"; DestDir: "{app}\licenses"; Flags: ignoreversion
Source: "..\THIRD-PARTY-NOTICES.md"; DestDir: "{app}\licenses"; Flags: ignoreversion
Source: "..\resources\rime\runtime\LICENSE-librime.txt"; DestDir: "{app}\licenses"; Flags: ignoreversion
Source: "..\App\build\LocalPinyin.dll"; DestDir: "{app}"; Flags: ignoreversion regserver restartreplace uninsrestartdelete

[Registry]
; The development DLL also registers a per-user COM class. Supply a machine
; class so activation works when a different administrator approves the UAC prompt.
Root: HKLM64; Subkey: "Software\Classes\CLSID\{{{#Service}}\InprocServer32"; ValueType: string; ValueData: "{app}\LocalPinyin.dll"; Flags: uninsdeletekey
Root: HKLM64; Subkey: "Software\Classes\CLSID\{{{#Service}}\InprocServer32"; ValueType: string; ValueName: "ThreadingModel"; ValueData: "Apartment"

[Icons]
Name: "{commonprograms}\OpenIME 设置"; Filename: "{app}\settings\OpenIMESettings.exe"

[UninstallRun]
Filename: "{app}\settings\OpenIMESettings.exe"; Parameters: "--disable-profile"; Flags: runhidden waituntilterminated; RunOnceId: DisableOpenIME

[Code]
procedure CurStepChanged(CurStep: TSetupStep);
var
  ResultCode: Integer;
begin
  if CurStep = ssPostInstall then
    if not ExecAsOriginalUser(ExpandConstant('{app}\settings\OpenIMESettings.exe'),
        '--enable-profile', '', SW_HIDE, ewWaitUntilTerminated, ResultCode) or (ResultCode <> 0) then
      SuppressibleMsgBox('Windows 未能启用当前用户的输入法。请在开始菜单打开「OpenIME 设置」的安装目录，运行 OpenIMESettings.exe --enable-profile，或在 Windows 的中文语言选项中添加 OpenIME 拼音。', mbInformation, MB_OK, IDOK);
end;
