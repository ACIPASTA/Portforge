; PortForge installer for Windows (Inno Setup 7).
;
;   python scripts/package.py --build build --platform windows-x64
;   iscc /DAppVersion=1.0.0 installer\windows\setup.iss
;
; The first command collects the program files in dist\stage\windows-x64.

#ifndef AppVersion
  #define VersionFile FileOpen("..\..\VERSION")
  #define AppVersion Trim(FileRead(VersionFile))
  #expr FileClose(VersionFile)
#endif
#ifndef StageDir
  #define StageDir "..\..\dist\stage\windows-x64"
#endif
#ifndef OutputDir
  #define OutputDir "..\..\dist"
#endif
; Windows wants four plain numbers; a pre-release suffix stays out of them.
#if Pos("-", AppVersion) > 0
  #define NumericVersion Copy(AppVersion, 1, Pos("-", AppVersion) - 1)
#else
  #define NumericVersion AppVersion
#endif

; ---- optional runtimes ------------------------------------------------------
; Fetched from their publishers while installing and checked against these
; SHA-256 values. Update address, size and hash together. "Disk" is the space
; the unpacked files need, about.
#ifndef PhpUrl
  #define PhpVersion "8.4.29"
  #define PhpUrl "https://downloads.php.net/~windows/releases/archives/php-8.4.29-nts-Win32-vs17-x64.zip"
  #define PhpHash "ed349675f2a8d34dd19867285465ee594e24157c4969c1fe7538366892f0eaa6"
  #define PhpSize "35367230"
  #define PhpDisk "96300000"
#endif
#ifndef MariaDbUrl
  #define MariaDbVersion "11.8.10"
  #define MariaDbUrl "https://archive.mariadb.org/mariadb-11.8.10/winx64-packages/mariadb-11.8.10-winx64.zip"
  #define MariaDbHash "05d04b46763ea3dc9111bfc82dc061e0a158c682a73d31ba34b13f2653c88d17"
  #define MariaDbSize "99027722"
  #define MariaDbDisk "221700000"
#endif
#ifndef JavaUrl
  #define JavaVersion "21.0.13.1"
  #define JavaUrl "https://github.com/adoptium/temurin21-binaries/releases/download/jdk-21.0.13.1%2B2/OpenJDK21U-jre_x64_windows_hotspot_21.0.13.1_2.zip"
  #define JavaHash "e15ee1e54a5a3b38027a09cedfa87bc3348d7dd3ce50866dd3d9671d7fffc6c1"
  #define JavaSize "49108427"
  #define JavaDisk "140000000"
#endif

[Setup]
AppId={{6F0B7C52-3E0C-4B0E-9B53-5D0C5B1B7A41}
AppName=PortForge
AppVersion={#AppVersion}
AppVerName=PortForge {#AppVersion}
AppPublisher=PortForge contributors
VersionInfoVersion={#NumericVersion}
DefaultDirName={autopf}\PortForge
DefaultGroupName=PortForge
DisableProgramGroupPage=yes
; No administrator rights needed; the first page offers "for all users".
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog commandline
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.17763
ArchiveExtraction=full
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern dynamic
SetupIconFile=..\..\src\tray\portforge.ico
UninstallDisplayIcon={app}\portforge-tray.exe
UninstallDisplayName=PortForge {#AppVersion}
LicenseFile=..\..\LICENSE
OutputDir={#OutputDir}
OutputBaseFilename=PortForge-v{#AppVersion}-windows-x64-setup
; A running PortForge is shut down by the code below, never killed: its
; database has to reach the disk first.
CloseApplications=no

[Languages]
Name: "en"; MessagesFile: "compiler:Default.isl"
Name: "tr"; MessagesFile: "compiler:Languages\Turkish.isl"

[CustomMessages]
en.TypeStandard=Standard: web server, PHP and MariaDB
en.TypeFull=Everything, including Java
en.TypeCompact=Only PortForge (use your own PHP, MariaDB and Java)
en.TypeCustom=Custom
en.CompCore=PortForge web server, control panel and tray icon
en.CompRuntimes=Runtimes (downloaded from their publishers while installing)
en.TaskDesktop=Create a desktop shortcut
en.TaskAutostart=Start PortForge when I sign in
en.TaskService=Run as a Windows service, even when nobody is signed in
en.TaskFirewall=Let devices in private networks reach the web server (Windows Firewall rule)
en.GroupSystem=System:
en.IconSites=Sites folder
en.IconReadme=Read me
en.RunNow=Start PortForge and open the control panel
en.RunService=Installing the Windows service...
en.RunFirewall=Adding the firewall rule...
en.StopFailed=PortForge is still running and could not be shut down. Quit it from its tray icon or control panel, then try again.
en.NeedRedist=PHP and MariaDB need the Microsoft Visual C++ Redistributable (x64), which is not installed on this computer.%n%nDownload it from Microsoft and install it before you start them:%nhttps://aka.ms/vs/17/release/vc_redist.x64.exe
en.UninstallQuestion=PortForge will be removed from this computer.
en.UninstallKeep=Your sites, databases, backups and settings are kept in:
en.UninstallPurge=Also delete all of this permanently
en.UninstallSure=Delete all sites, databases, backups and settings in this folder?%n%n%1%n%nThis cannot be undone.
tr.TypeStandard=Standart: web sunucusu, PHP ve MariaDB
tr.TypeFull=Java dahil her şey
tr.TypeCompact=Yalnızca PortForge (kendi PHP, MariaDB ve Java kurulumunuzla)
tr.TypeCustom=Özel
tr.CompCore=PortForge web sunucusu, kontrol paneli ve bildirim alanı simgesi
tr.CompRuntimes=Çalışma ortamları (kurulum sırasında yayıncılarından indirilir)
tr.TaskDesktop=Masaüstü kısayolu oluştur
tr.TaskAutostart=Oturum açtığımda PortForge'u başlat
tr.TaskService=Kimse oturum açmamışken de çalışan bir Windows hizmeti olarak kur
tr.TaskFirewall=Özel ağlardaki cihazların web sunucusuna erişmesine izin ver (Windows Güvenlik Duvarı kuralı)
tr.GroupSystem=Sistem:
tr.IconSites=Siteler klasörü
tr.IconReadme=Beni oku
tr.RunNow=PortForge'u başlat ve kontrol panelini aç
tr.RunService=Windows hizmeti kuruluyor...
tr.RunFirewall=Güvenlik duvarı kuralı ekleniyor...
tr.StopFailed=PortForge hâlâ çalışıyor ve kapatılamadı. Bildirim alanı simgesinden veya kontrol panelinden kapatıp yeniden deneyin.
tr.NeedRedist=PHP ve MariaDB, bu bilgisayarda kurulu olmayan Microsoft Visual C++ Redistributable (x64) paketine gerek duyar.%n%nOnları başlatmadan önce paketi Microsoft'tan indirip kurun:%nhttps://aka.ms/vs/17/release/vc_redist.x64.exe
tr.UninstallQuestion=PortForge bu bilgisayardan kaldırılacak.
tr.UninstallKeep=Siteleriniz, veritabanlarınız, yedekleriniz ve ayarlarınız burada saklanır:
tr.UninstallPurge=Bunların tümünü de kalıcı olarak sil
tr.UninstallSure=Bu klasördeki tüm siteler, veritabanları, yedekler ve ayarlar silinsin mi?%n%n%1%n%nBu işlem geri alınamaz.

[Types]
Name: "standard"; Description: "{cm:TypeStandard}"
Name: "full"; Description: "{cm:TypeFull}"
Name: "compact"; Description: "{cm:TypeCompact}"
Name: "custom"; Description: "{cm:TypeCustom}"; Flags: iscustom

[Components]
Name: "core"; Description: "{cm:CompCore}"; Types: standard full compact custom; Flags: fixed
Name: "runtimes"; Description: "{cm:CompRuntimes}"; Types: standard full
Name: "runtimes\php"; Description: "PHP {#PhpVersion}"; Types: standard full
Name: "runtimes\mariadb"; Description: "MariaDB {#MariaDbVersion}"; Types: standard full
Name: "runtimes\java"; Description: "Java {#JavaVersion} (Eclipse Temurin JRE)"; Types: full

[Tasks]
Name: "desktop"; Description: "{cm:TaskDesktop}"
Name: "autostart"; Description: "{cm:TaskAutostart}"; GroupDescription: "{cm:GroupSystem}"; Flags: unchecked
Name: "service"; Description: "{cm:TaskService}"; GroupDescription: "{cm:GroupSystem}"; Flags: unchecked; Check: IsAdminInstallMode
Name: "firewall"; Description: "{cm:TaskFirewall}"; GroupDescription: "{cm:GroupSystem}"; Flags: unchecked; Check: IsAdminInstallMode

[InstallDelete]
; Runtimes are program files, so an update replaces them. Everything that
; belongs to the user lives in the home folder, not here.
Type: filesandordirs; Name: "{app}\runtimes\php"; Components: runtimes\php
Type: filesandordirs; Name: "{app}\runtimes\mariadb"; Components: runtimes\mariadb
Type: filesandordirs; Name: "{app}\runtimes\java"; Components: runtimes\java

[Files]
Source: "{#StageDir}\portforge.exe"; DestDir: "{app}"; Components: core; Flags: ignoreversion
Source: "{#StageDir}\portforge-tray.exe"; DestDir: "{app}"; Components: core; Flags: ignoreversion
Source: "{#StageDir}\docs\*"; DestDir: "{app}\docs"; Components: core; Flags: ignoreversion recursesubdirs
Source: "{#PhpUrl}"; DestName: "php.zip"; DestDir: "{app}\runtimes\php"; Components: runtimes\php; \
  Hash: "{#PhpHash}"; ExternalSize: {#PhpDisk}; Flags: external download extractarchive recursesubdirs createallsubdirs ignoreversion
Source: "{#MariaDbUrl}"; DestName: "mariadb.zip"; DestDir: "{app}\runtimes\mariadb"; Components: runtimes\mariadb; Excludes: "*.pdb,*.lib"; \
  Hash: "{#MariaDbHash}"; ExternalSize: {#MariaDbDisk}; Flags: external download extractarchive recursesubdirs createallsubdirs ignoreversion
Source: "{#JavaUrl}"; DestName: "java.zip"; DestDir: "{app}\runtimes\java"; Components: runtimes\java; \
  Hash: "{#JavaHash}"; ExternalSize: {#JavaDisk}; Flags: external download extractarchive recursesubdirs createallsubdirs ignoreversion

[Icons]
Name: "{group}\PortForge"; Filename: "{app}\portforge-tray.exe"; Parameters: "--open{code:HomeArg}"
Name: "{group}\{cm:IconSites}"; Filename: "{code:Home}\sites"
Name: "{group}\{cm:IconReadme}"; Filename: "{app}\docs\{code:ReadmeName}"
Name: "{group}\{cm:UninstallProgram,PortForge}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\PortForge"; Filename: "{app}\portforge-tray.exe"; Parameters: "--open{code:HomeArg}"; Tasks: desktop
Name: "{autostartup}\PortForge"; Filename: "{app}\portforge-tray.exe"; Parameters: "--start{code:HomeArg}"; Tasks: autostart

[Run]
Filename: "{app}\portforge.exe"; Parameters: "service install"; StatusMsg: "{cm:RunService}"; Tasks: service; Flags: runhidden
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=PortForge"; Check: IsAdminInstallMode; Flags: runhidden
Filename: "{sys}\netsh.exe"; \
  Parameters: "advfirewall firewall add rule name=PortForge dir=in action=allow protocol=TCP profile=private,domain program=""{app}\portforge.exe"""; \
  StatusMsg: "{cm:RunFirewall}"; Tasks: firewall; Flags: runhidden
Filename: "{app}\portforge-tray.exe"; Parameters: "--open{code:HomeArg}"; Description: "{cm:RunNow}"; Flags: nowait postinstall skipifsilent

[UninstallDelete]
; Files that extracted runtimes wrote beside themselves
Type: filesandordirs; Name: "{app}\runtimes"

[Code]
const
  WM_CLOSE = $0010;

var
  PurgeData: Boolean;

{ ---- where the data lives ---- }
function UserHome: String;
begin
  Result := ExpandConstant('{localappdata}\PortForge');
end;

function ServiceHome: String;
begin
  Result := ExpandConstant('{commonappdata}\PortForge');
end;

function Home(Param: String): String;
begin
  if WizardIsTaskSelected('service') then
    Result := ServiceHome
  else
    Result := UserHome;
end;

{ The tray icon has to look after the instance the service runs. }
function HomeArg(Param: String): String;
begin
  if WizardIsTaskSelected('service') then
    Result := ' --home "' + ServiceHome + '"'
  else
    Result := '';
end;

function ReadmeName(Param: String): String;
begin
  if ActiveLanguage = 'tr' then
    Result := 'README.tr.md'
  else
    Result := 'README.md';
end;

{ ---- stopping a running PortForge ---- }
procedure CloseTray;
var
  Window: HWND;
  I: Integer;
begin
  Window := FindWindowByClassName('PortForgeTray');
  if Window = 0 then
    Exit;
  PostMessage(Window, WM_CLOSE, 0, 0);
  for I := 1 to 30 do begin
    if FindWindowByClassName('PortForgeTray') = 0 then
      Exit;
    Sleep(100);
  end;
end;

{ The commands return after the database has written everything to disk.
  Exit code 3 means that nothing was running. }
function StopPortForge(AppDir: String): Boolean;
var
  Core: String;
  Code: Integer;
begin
  Result := True;
  Core := AppDir + '\portforge.exe';
  if not FileExists(Core) then
    Exit;
  CloseTray;
  if IsAdminInstallMode and (not Exec(Core, 'service uninstall', '', SW_HIDE, ewWaitUntilTerminated, Code) or (Code <> 0)) then
    Result := False;
  if not Exec(Core, 'shutdown', '', SW_HIDE, ewWaitUntilTerminated, Code) or ((Code <> 0) and (Code <> 3)) then
    Result := False;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Result := '';
  if not StopPortForge(ExpandConstant('{app}')) then
    Result := CustomMessage('StopFailed');
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if (CurStep = ssPostInstall) and (WizardIsComponentSelected('runtimes\php') or WizardIsComponentSelected('runtimes\mariadb')) and
     not (FileExists(ExpandConstant('{sys}\vcruntime140.dll')) and FileExists(ExpandConstant('{sys}\vcruntime140_1.dll'))) then
    SuppressibleMsgBox(CustomMessage('NeedRedist'), mbInformation, MB_OK, IDOK);
end;

{ ---- uninstalling ---- }
function DataFolders: TStringList;
begin
  Result := TStringList.Create;
  if DirExists(UserHome) then
    Result.Add(UserHome);
  if IsAdminInstallMode and DirExists(ServiceHome) then
    Result.Add(ServiceHome);
end;

function HasSwitch(Name: String): Boolean;
var
  I: Integer;
begin
  Result := False;
  for I := 1 to ParamCount do
    if CompareText(ParamStr(I), Name) = 0 then
      Result := True;
end;

{ One extra question, with the safe answer already chosen. }
function AskAboutData(Folders: String): Boolean;
var
  Form: TSetupForm;
  Text, List: TNewStaticText;
  Box: TNewCheckBox;
  OK, No: TNewButton;
begin
  Form := CreateCustomForm(ScaleX(460), ScaleY(210), False, True);
  try
    Form.Caption := 'PortForge';
    Text := TNewStaticText.Create(Form);
    Text.Parent := Form;
    Text.SetBounds(ScaleX(16), ScaleY(16), ScaleX(428), ScaleY(48));
    Text.AutoSize := False;
    Text.WordWrap := True;
    Text.Caption := CustomMessage('UninstallQuestion') + #13#10 + CustomMessage('UninstallKeep');
    List := TNewStaticText.Create(Form);
    List.Parent := Form;
    List.SetBounds(ScaleX(16), ScaleY(68), ScaleX(428), ScaleY(44));
    List.AutoSize := False;
    List.WordWrap := True;
    List.Caption := Folders;
    Box := TNewCheckBox.Create(Form);
    Box.Parent := Form;
    Box.SetBounds(ScaleX(16), ScaleY(120), ScaleX(428), ScaleY(20));
    Box.Caption := CustomMessage('UninstallPurge');
    Box.Checked := False;
    OK := TNewButton.Create(Form);
    OK.Parent := Form;
    OK.SetBounds(ScaleX(264), ScaleY(166), ScaleX(85), ScaleY(26));
    OK.Caption := SetupMessage(msgButtonOK);
    OK.ModalResult := mrOk;
    OK.Default := True;
    No := TNewButton.Create(Form);
    No.Parent := Form;
    No.SetBounds(ScaleX(358), ScaleY(166), ScaleX(85), ScaleY(26));
    No.Caption := SetupMessage(msgButtonCancel);
    No.ModalResult := mrCancel;
    No.Cancel := True;
    Result := Form.ShowModal = mrOk;
    PurgeData := Result and Box.Checked;
  finally
    Form.Free;
  end;
  if PurgeData then
    Result := MsgBox(FmtMessage(CustomMessage('UninstallSure'), [Folders]), mbConfirmation, MB_YESNO or MB_DEFBUTTON2) = IDYES;
end;

function InitializeUninstall: Boolean;
var
  Folders: TStringList;
begin
  Result := True;
  PurgeData := False;
  if UninstallSilent then
    PurgeData := HasSwitch('/PURGEDATA') { unattended: data stays unless asked for }
  else begin
    Folders := DataFolders;
    try
      if Folders.Count > 0 then
        Result := AskAboutData(Trim(Folders.Text));
    finally
      Folders.Free;
    end;
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  Code, I: Integer;
  Folders: TStringList;
begin
  { After the last confirmation and before the first change }
  if (CurUninstallStep = usAppMutexCheck) and not StopPortForge(ExpandConstant('{app}')) then begin
    SuppressibleMsgBox(CustomMessage('StopFailed'), mbError, MB_OK, IDOK);
    Abort;
  end;
  if (CurUninstallStep = usUninstall) and IsAdminInstallMode then begin
    { Both only ever touch what PortForge itself added. }
    Exec(ExpandConstant('{app}\portforge.exe'), 'hosts remove', '', SW_HIDE, ewWaitUntilTerminated, Code);
    Exec(ExpandConstant('{sys}\netsh.exe'), 'advfirewall firewall delete rule name=PortForge', '', SW_HIDE, ewWaitUntilTerminated, Code);
  end;
  if (CurUninstallStep = usPostUninstall) and PurgeData then begin
    Folders := DataFolders;
    try
      for I := 0 to Folders.Count - 1 do
        DelTree(Folders[I], True, True, True);
    finally
      Folders.Free;
    end;
  end;
end;
