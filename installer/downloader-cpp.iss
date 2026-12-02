; Build with scripts\build-installer.ps1 after compiling the Release payload.

#ifndef AppVersion
  #define AppVersion "0.9.0"
#endif
#ifndef SrcDir
  #define SrcDir "..\build-release-win64"
#endif
#define AppName "Downloader C++"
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
Name: "chinesetraditional"; MessagesFile: "ChineseTraditional.isl"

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

function PathEntryPosition(const Paths, Dir: String): Integer;
begin
  Result := Pos(';' + Uppercase(Dir) + ';', ';' + Uppercase(Paths) + ';');
end;

procedure AddToPath(const Dir: String);
var
  Paths, OwnedDir: String;
  PathWasMissing: Boolean;
begin
  if Pos(';', Dir) > 0 then begin
    Log('Cannot add the installation directory to PATH because it contains a semicolon.');
    exit;
  end;
  PathWasMissing := not RegQueryStringValue(HKCU, EnvironmentKey, 'Path', Paths);
  if PathWasMissing then begin
    if RegValueExists(HKCU, EnvironmentKey, 'Path') then begin
      Log('The user PATH exists but could not be read as a string.');
      exit;
    end;
    Paths := '';
  end;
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
  if PathWasMissing then begin
    if not RegWriteDWordValue(HKCU, InstallerKey, CreatedPathValue, 1) then begin
      RegDeleteValue(HKCU, InstallerKey, PathOwnerValue);
      Log('Could not record the missing user PATH value.');
      exit;
    end;
  end;
  if not RegWriteExpandStringValue(HKCU, EnvironmentKey, 'Path', Paths + Dir) then begin
    RegDeleteValue(HKCU, InstallerKey, PathOwnerValue);
    RegDeleteValue(HKCU, InstallerKey, CreatedPathValue);
    Log('Could not update the user PATH.');
  end;
end;

procedure RemoveOwnedPath;
var
  Paths, AddedDir: String;
  EntryStart: Integer;
  Updated: Boolean;
begin
  if not RegQueryStringValue(HKCU, InstallerKey, PathOwnerValue, AddedDir) then
    exit;
  if (AddedDir <> '') and RegQueryStringValue(HKCU, EnvironmentKey, 'Path', Paths) then begin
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
        Updated := RegWriteExpandStringValue(HKCU, EnvironmentKey, 'Path', Paths);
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
