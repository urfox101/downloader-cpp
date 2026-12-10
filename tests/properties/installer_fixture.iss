#define AppName "Downloader"
[Setup]
AppName=Installer properties
AppVersion=1
CreateAppDir=no
Uninstallable=no
PrivilegesRequired=lowest
OutputDir=.
OutputBaseFilename=fixture
Compression=none

[Code]
; INSERT CONSTANTS
var
  StoredPath, Owner, PreviousDir, ChosenDir: String;
  Kind: Cardinal;
  Created, Launched: Boolean;
  Clock, KeyUntil, FileUntil, OwnerUntil: Integer;

function GetRegistryValue(Root: INT_PTR; Key, Name: String; Flags: Cardinal;
  var Typ: Cardinal; Data: UINT_PTR; var Size: Cardinal): Longint;
begin
  Typ := Kind;
  if Typ = 0 then Result := 2 else Result := 0;
end;

function FakeRegQueryStringValue(Root: Integer; Key, Name: String; var Value: String): Boolean;
begin
  if Name = 'Path' then begin Value := StoredPath; Result := Kind <> 0; end
  else if Name = 'UninstallString' then begin Value := 'old.exe'; Result := True; end
  else begin Value := Owner; Result := (Owner <> '') and (not Launched or (Clock < OwnerUntil)); end;
end;

function FakeRegWriteStringValue(Root: Integer; Key, Name, Value: String): Boolean;
begin
  if Name = 'Path' then begin Kind := 1; StoredPath := Value; end else Owner := Value;
  Result := True;
end;

function FakeRegWriteExpandStringValue(Root: Integer; Key, Name, Value: String): Boolean;
begin
  Kind := 2;
  StoredPath := Value;
  Result := True;
end;

function FakeRegWriteDWordValue(Root: Integer; Key, Name: String; Value: Cardinal): Boolean;
begin
  Created := Value <> 0;
  Result := True;
end;

function FakeRegDeleteValue(Root: Integer; Key, Name: String): Boolean;
begin
  if Name = 'Path' then begin Kind := 0; StoredPath := ''; end
  else if Name = 'AddedPath' then Owner := '' else Created := False;
  Result := True;
end;

function FakeRegValueExists(Root: Integer; Key, Name: String): Boolean;
begin
  if Name = 'Path' then Result := Kind <> 0 else Result := Created;
end;

procedure FakeRegDeleteKeyIfEmpty(Root: Integer; Key: String);
begin
end;

function FakeRegKeyExists(Root: Integer; Key: String): Boolean;
begin
  Result := not Launched or (Clock < KeyUntil);
end;

function FakeFileExists(Name: String): Boolean;
begin
  Result := not Launched or (Clock < FileUntil);
end;

function FakeExec(Name, Params, Dir: String; Show: Integer; Wait: TExecWait; var Code: Integer): Boolean;
begin
  Launched := True;
  Code := 0;
  Result := True;
end;

procedure FakeSleep(Milliseconds: Integer);
begin
  Clock := Clock + Milliseconds;
  if Clock > 60500 then RaiseException('unexpected unbounded wait');
end;

; INSERT PROCEDURES

procedure Check(ok: Boolean; What: String; Index: Integer);
begin
  if not ok then RaiseException(What + ', case ' + IntToStr(Index));
end;

procedure CheckPaths;
var
  InitialKind: Cardinal;
  I: Integer;
  Before, Dir: String;
begin
  for I := 0 to 47 do begin
    InitialKind := I mod 3;
    Kind := InitialKind;
    Before := '';
    if (Kind <> 0) and (I mod 4 <> 0) then
      Before := '%USERPROFILE%\Literal ' + IntToStr(I * 37) + ';C:\工具 ' + IntToStr(I);
    Dir := 'C:\Installed ' + IntToStr(I * 53);
    StoredPath := Before;
    Owner := '';
    Created := False;
    Launched := False;
    AddToPath(Dir);
    if InitialKind <> 0 then Check(Kind = InitialKind, 'install changed PATH type', I)
    else Check(Kind = 2, 'missing PATH initialization', I);
    if Before = '' then Check(StoredPath = Dir, 'initial PATH content', I)
    else Check(StoredPath = Before + ';' + Dir, 'append PATH', I);
    RemoveOwnedPath;
    Check((Kind = InitialKind) and (StoredPath = Before), 'uninstall PATH round trip', I);
  end;
end;

#if defined(Testall) || defined(Testwait)
procedure CheckWait;
var
  I, Expected: Integer;
  Restart: Boolean;
  Err, ExplicitDir: String;
begin
  for I := 0 to 79 do begin
    PreviousDir := 'C:\' + IntToStr(I * 17) + '\Downloader C++';
    ExplicitDir := 'D:\Chosen ' + IntToStr(I);
    if I mod 2 = 0 then ChosenDir := PreviousDir else ChosenDir := ExplicitDir;
    ChooseDir;
    if I mod 2 = 0 then Check(ExtractFileName(ChosenDir) = 'Downloader', 'legacy default', I)
    else Check(ChosenDir = ExplicitDir, 'explicit /DIR', I);
    Owner := PreviousDir;
    if I mod 4 = 0 then Owner := '';
    KeyUntil := (I * 1031) mod 4300;
    FileUntil := (I * 211) mod 3900;
    OwnerUntil := (I * 491) mod 7100;
    Expected := KeyUntil;
    if FileUntil > Expected then Expected := FileUntil;
    if (Owner <> '') and (OwnerUntil > Expected) then Expected := OwnerUntil;
    Clock := 0;
    Launched := False;
    Restart := False;
    Err := PrepareToInstall(Restart);
    Check(Launched and (Err = '') and (Clock >= Expected) and (Clock < Expected + 250),
      'returned before cleanup or excessively late', I);
  end;
end;
#endif

function InitializeSetup(): Boolean;
var
  Msg: String;
begin
  try
    #if defined(Testall) || defined(Testpath)
    CheckPaths;
    #endif
    #if defined(Testall) || defined(Testwait)
    CheckWait;
    #endif
    Msg := 'PASS';
  except
    Msg := GetExceptionMessage;
  end;
  SaveStringToFile(ExpandConstant('{param:RESULT}'), Msg, False);
  Result := False;
end;
