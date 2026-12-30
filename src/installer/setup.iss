; 飞卓桌面盒子（FeiZhuo DeskBox）安装脚本 —— Inno Setup 6
; 编译： ISCC.exe /Qp setup.iss
; 产物： dist\飞卓桌面盒子_v23_安装包.exe

#define AppName        "桌面盒子"
#define AppNameEn      "FeiZhuo DeskBox"
#define AppVersion     "23.2.4"
#define AppPublisher   "飞卓软件 FzDesker"
#define AppURL         "https://www.80pm.com"
#define AppExeName     "FeiZhuoDeskBox.exe"
#define SourceExe      "..\..\app\FeiZhuoDeskBox.exe"

[Setup]
; AppId 一旦发布就不要改，卸载/升级靠它认领
AppId={{8F3C1A62-7E5D-4B21-9C4A-DESKBOX0001}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
AppPublisher={#AppPublisher}
AppPublisherURL={#AppURL}
AppSupportURL={#AppURL}
AppUpdatesURL={#AppURL}

DefaultDirName={autopf}\FeiZhuoDeskBox
DefaultGroupName={#AppName}
DisableProgramGroupPage=yes
PrivilegesRequired=admin
PrivilegesRequiredOverridesAllowed=commandline
MinVersion=10.0

OutputDir=..\..
OutputBaseFilename=桌面盒子_v23.2.4_安装包
SetupIconFile=app.ico
UninstallDisplayIcon={app}\{#AppExeName}
UninstallDisplayName={#AppName} {#AppVersion}
VersionInfoVersion={#AppVersion}.0
VersionInfoTextVersion={#AppVersion}
VersionInfoProductName={#AppName}
VersionInfoProductVersion={#AppVersion}
VersionInfoCompany={#AppPublisher}
VersionInfoDescription={#AppName} 安装程序
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
CloseApplications=yes
CloseApplicationsFilter={#AppExeName}
RestartApplications=no
AllowNoIcons=yes
ArchitecturesAllowed=x86compatible
ArchitecturesInstallIn64BitMode=

[Languages]
Name: "cn"; MessagesFile: "ChineseSimplified.isl"
; 只保留简体中文，省掉"选择安装语言"这一步

[Tasks]
Name: "desktopicon"; Description: "创建桌面快捷方式"; GroupDescription: "附加任务:"; Flags: checkedonce
Name: "autostart";   Description: "开机自动启动（桌面图标始终收在盒子里）"; GroupDescription: "附加任务:"; Flags: checkedonce

[Files]
Source: {#SourceExe};       DestDir: "{app}"; DestName: "{#AppExeName}"; Flags: ignoreversion
Source: "..\..\app\app.ico"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\..\app\使用说明.txt"; DestDir: "{app}"; Flags: ignoreversion isreadme

[Icons]
Name: "{group}\{#AppName}";              Filename: "{app}\{#AppExeName}"; IconFilename: "{app}\app.ico"
Name: "{group}\使用说明";                 Filename: "{app}\使用说明.txt"
Name: "{group}\卸载 {#AppName}";          Filename: "{uninstallexe}"
Name: "{autodesktop}\{#AppName}";        Filename: "{app}\{#AppExeName}"; IconFilename: "{app}\app.ico"; Tasks: desktopicon

[Registry]
; 管理员安装写 HKLM，普通用户安装写 HKCU —— 保证"装给谁就谁开机启动"
Root: HKLM; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: string; \
    ValueName: "FeiZhuoDeskBox"; ValueData: """{app}\{#AppExeName}"""; Flags: uninsdeletevalue; Tasks: autostart

[Run]
Filename: "{app}\{#AppExeName}"; Description: "立即启动 {#AppName}"; Flags: nowait postinstall skipifsilent

[UninstallDelete]
; 只删程序目录里的日志/缓存，用户配置（%APPDATA%\FeiZhuoDeskBox）默认保留，盒子里的文件不会被删
Type: files; Name: "{app}\deskbox.log"
