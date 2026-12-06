; Build with scripts\build-installer.ps1 after compiling the Release payload.

#ifndef AppVersion
  #define AppVersion "0.11.1"
#endif
#ifndef SrcDir
  #define SrcDir "..\build-release-win64"
#endif
#define AppName "Downloader"
#define AppExe "downloader-gui.exe"

[Setup]
; Stable AppId so upgrades install in place cleanly.
AppId={{6C1F7E52-0B7A-4C2E-9E3B-5B8D2A41D7C4}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
AppPublisher=Ke Sheng Da
AppPublisherURL=https://github.com/urfox101/downloader-cpp
AppSupportURL=https://github.com/urfox101/downloader-cpp/issues
AppUpdatesURL=https://github.com/urfox101/downloader-cpp/releases
VersionInfoVersion={#AppVersion}
DefaultDirName={autopf}\{#AppName}
DefaultGroupName={#AppName}
DisableProgramGroupPage=yes
LicenseFile=..\LICENSE
OutputDir=..\dist
OutputBaseFilename=downloader-cpp-setup-windows-x64
SetupIconFile=downloader.ico
WizardSmallImageFile=wizard-small.bmp
WizardImageFile=wizard-banner.bmp
WizardImageAlphaFormat=defined
UninstallDisplayIcon={app}\{#AppExe}
UninstallDisplayName={#AppName} {#AppVersion}
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
PrivilegesRequired=lowest
ChangesEnvironment=yes
CloseApplications=yes
RestartApplications=no
ShowLanguageDialog=auto

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"
; Upstream 6.5+ translation from jrsoftware/issrc commit ba3eb2dfdca1a43b9ac06d0cba9568e374c3e03b.
Name: "chinesetraditional"; MessagesFile: "ChineseTraditional.isl"; LicenseFile: "LICENSE.zh-TW.txt"

[CustomMessages]
chinesetraditional.TaskPath=將 dlx 與 dlxctl 命令列工具加入使用者 PATH
chinesetraditional.GroupIntegration=命令列工具：
english.TaskPath=Add dlx and dlxctl command-line tools to your PATH
english.GroupIntegration=Command-line tools:

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked
Name: "addtopath"; Description: "{cm:TaskPath}"; GroupDescription: "{cm:GroupIntegration}"; Flags: unchecked

[Files]
Source: "{#SrcDir}\downloader-gui.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#SrcDir}\dlx.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#SrcDir}\dlxctl.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#SrcDir}\downloader-host.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\extension\*"; DestDir: "{app}\extension"; Excludes: "EXTENSION_ID"; Flags: ignoreversion recursesubdirs
Source: "..\README.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\LICENSE"; DestDir: "{app}"; DestName: "LICENSE.txt"; Flags: ignoreversion
Source: "LICENSE.zh-TW.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\THIRD-PARTY-NOTICES.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "LICENSE-Inno-Setup.txt"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\{#AppName}"; Filename: "{app}\{#AppExe}"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\{#AppExe}"; Tasks: desktopicon

[Run]
Filename: "{app}\{#AppExe}"; Description: "{cm:LaunchProgram,{#AppName}}"; Flags: nowait postinstall skipifsilent

[Code]
const
  EnvironmentKey = 'Environment';
  InstallerKey = 'Software\urfox101\Downloader C++ Setup';
  PathOwnerValue = 'AddedPath';
  CreatedPathValue = 'CreatedPathValue';
  CurrentUserHandle = -2147483647;  { Win32 HKEY_CURRENT_USER }
  ReadRawStringType = $10000006;  { RRF_NOEXPAND | RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ }
  RegistryValueMissing = 2;  { ERROR_FILE_NOT_FOUND }
  RegistryString = 1;  { REG_SZ }
  RegistryExpandString = 2;  { REG_EXPAND_SZ }
  { Releases up to 0.10.0 installed into "Downloader C++"; upgrades move to "Downloader". }
  LegacyDirName = 'Downloader C++';
  UninstallKey = 'Software\Microsoft\Windows\CurrentVersion\Uninstall\{6C1F7E52-0B7A-4C2E-9E3B-5B8D2A41D7C4}_is1';

function GetRegistryValue(RootKey: INT_PTR; SubKey, ValueName: String;
  Flags: Cardinal; var ValueType: Cardinal; Data: UINT_PTR;
  var DataSize: Cardinal): Longint;
  external 'RegGetValueW@advapi32.dll stdcall';

function ReadUserPath(var Paths: String; var ValueType: Cardinal): Boolean;
var
  Status: Longint;
  DataSize: Cardinal;
begin
  Paths := '';
  ValueType := 0;
  DataSize := 0;
  Status := GetRegistryValue(CurrentUserHandle, EnvironmentKey, 'Path',
    ReadRawStringType, ValueType, 0, DataSize);
  if Status = RegistryValueMissing then begin
    ValueType := 0;
    Result := True;
    exit;
  end;
  Result := (Status = 0) and RegQueryStringValue(HKCU, EnvironmentKey, 'Path', Paths);
  if not Result then
    Log('Could not read the user PATH without changing its registry type.');
end;

function WriteUserPath(const Paths: String; ValueType: Cardinal): Boolean;
begin
  if ValueType = RegistryString then
    Result := RegWriteStringValue(HKCU, EnvironmentKey, 'Path', Paths)
  else
    Result := RegWriteExpandStringValue(HKCU, EnvironmentKey, 'Path', Paths);
end;

function PathEntryPosition(const Paths, Dir: String): Integer;
begin
  Result := Pos(';' + Uppercase(Dir) + ';', ';' + Uppercase(Paths) + ';');
end;

procedure AddToPath(const Dir: String);
var
  Paths, OwnedDir: String;
  ValueType: Cardinal;
begin
  if Pos(';', Dir) > 0 then begin
    Log('Cannot add the installation directory to PATH because it contains a semicolon.');
    exit;
  end;
  if not ReadUserPath(Paths, ValueType) then
    exit;
  if PathEntryPosition(Paths, Dir) > 0 then
    exit;
  if RegQueryStringValue(HKCU, InstallerKey, PathOwnerValue, OwnedDir) and
     (CompareText(OwnedDir, Dir) <> 0) then begin
    Log('A different installation directory is already managed in PATH.');
    exit;
  end;
  if Paths <> '' then
    Paths := Paths + ';';
  if not RegWriteStringValue(HKCU, InstallerKey, PathOwnerValue, Dir) then begin
    Log('Could not record ownership of the PATH entry.');
    exit;
  end;
  if ValueType = 0 then begin
    if not RegWriteDWordValue(HKCU, InstallerKey, CreatedPathValue, 1) then begin
      RegDeleteValue(HKCU, InstallerKey, PathOwnerValue);
      Log('Could not record the missing user PATH value.');
      exit;
    end;
    ValueType := RegistryExpandString;
  end;
  if not WriteUserPath(Paths + Dir, ValueType) then begin
    RegDeleteValue(HKCU, InstallerKey, PathOwnerValue);
    RegDeleteValue(HKCU, InstallerKey, CreatedPathValue);
    Log('Could not update the user PATH.');
  end;
end;

procedure RemoveOwnedPath;
var
  Paths, AddedDir: String;
  EntryStart: Integer;
  ValueType: Cardinal;
  Updated: Boolean;
begin
  if not RegQueryStringValue(HKCU, InstallerKey, PathOwnerValue, AddedDir) then
    exit;
  if not ReadUserPath(Paths, ValueType) then
    exit;
  if (AddedDir <> '') and (ValueType <> 0) then begin
    EntryStart := PathEntryPosition(Paths, AddedDir);
    if EntryStart > 0 then begin
      if EntryStart + Length(AddedDir) <= Length(Paths) then
        Delete(Paths, EntryStart, Length(AddedDir) + 1)
      else if EntryStart > 1 then
        Delete(Paths, EntryStart - 1, Length(AddedDir) + 1)
      else
        Paths := '';
      if (Paths = '') and RegValueExists(HKCU, InstallerKey, CreatedPathValue) then
        Updated := RegDeleteValue(HKCU, EnvironmentKey, 'Path')
      else
        Updated := WriteUserPath(Paths, ValueType);
      if not Updated then begin
        Log('Could not remove the installer-owned user PATH entry.');
        exit;
      end;
    end;
  end;
  RegDeleteValue(HKCU, InstallerKey, PathOwnerValue);
  RegDeleteValue(HKCU, InstallerKey, CreatedPathValue);
  RegDeleteKeyIfEmpty(HKCU, InstallerKey);
end;

function IsLegacyDir(const Dir: String): Boolean;
begin
  Result := (Dir <> '') and
    (CompareText(ExtractFileName(RemoveBackslashUnlessRoot(Dir)), LegacyDirName) = 0);
end;

procedure InitializeWizard;
begin
  { Only replace the remembered legacy folder; an explicit /DIR is kept. }
  if IsLegacyDir(WizardForm.PrevAppDir) and
     (CompareText(WizardForm.DirEdit.Text, WizardForm.PrevAppDir) = 0) then
    WizardForm.DirEdit.Text := ExpandConstant('{autopf}\{#AppName}');
end;

{ The uninstaller hands off to a copy of itself in TEMP and returns at once, so Exec
  cannot wait for it. Wait until its uninstall key, its uninstaller and (when it owned
  the PATH entry) its PATH ownership record are gone before this setup writes them. }
function LegacyUninstallFinished(const Uninstaller, OwnedPath: String): Boolean;
var
  Owner: String;
begin
  Result := not RegKeyExists(HKCU, UninstallKey) and not FileExists(Uninstaller);
  if Result and (OwnedPath <> '') and
     RegQueryStringValue(HKCU, InstallerKey, PathOwnerValue, Owner) then
    Result := CompareText(Owner, OwnedPath) <> 0;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  Uninstaller, OwnedPath: String;
  ExitCode, Waited: Integer;
begin
  Result := '';
  if not IsLegacyDir(WizardForm.PrevAppDir) or
     (CompareText(WizardForm.PrevAppDir, WizardDirValue) = 0) then
    exit;
  if not RegQueryStringValue(HKCU, UninstallKey, 'UninstallString', Uninstaller) then
    exit;
  Uninstaller := RemoveQuotes(Uninstaller);
  if not FileExists(Uninstaller) then
    exit;
  if not RegQueryStringValue(HKCU, InstallerKey, PathOwnerValue, OwnedPath) then
    OwnedPath := '';
  Log('Removing the previous installation in ' + WizardForm.PrevAppDir);
  if not Exec(Uninstaller, '/VERYSILENT /SUPPRESSMSGBOXES /NORESTART', '',
              SW_HIDE, ewWaitUntilTerminated, ExitCode) or (ExitCode <> 0) then begin
    Log('The previous installation could not be removed; continuing.');
    exit;
  end;
  Waited := 0;
  while not LegacyUninstallFinished(Uninstaller, OwnedPath) and (Waited < 60000) do begin
    Sleep(250);
    Waited := Waited + 250;
  end;
  if Waited >= 60000 then
    Log('The previous uninstaller did not finish within 60 seconds; continuing.')
  else
    Log(Format('The previous installation was removed after %d ms.', [Waited]));
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if (CurStep = ssPostInstall) and WizardIsTaskSelected('addtopath') then
    AddToPath(ExpandConstant('{app}'));
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usPostUninstall then
    RemoveOwnedPath;
end;
