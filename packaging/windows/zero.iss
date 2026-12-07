; zero's Windows installer: per user, no admin, ever.
;
;   ISCC /DVersion=0.5.1 /DBinDir=path\to\dir-with-zero.exe /O<outdir> packaging\windows\zero.iss
;
; Installs zero.exe into %LOCALAPPDATA%\Programs\zero (where install.ps1
; puts it too, so either upgrades the other), puts it on the user's PATH,
; adds a Start menu entry and a Windows Terminal profile, and registers an
; uninstaller under Apps & features -- all in the user's own hive.
;
; Upgrading while zero runs: Windows won't replace a running .exe, but lets
; it be renamed. The running one (your server, holding your windows) is set
; aside and keeps going; the next `zero` meets the new version, and the
; server hands its windows over. Nothing is closed to install.

#ifndef Version
  #define Version "0.0.0"
#endif
#ifndef BinDir
  #define BinDir "..\..\build\static"
#endif

[Setup]
AppId={{6F1C9E2A-6A0B-4C1D-9E8B-2E5A7D3C0F51}
AppName=zero
AppVersion={#Version}
AppVerName=zero {#Version}
AppPublisher=Ayush Bhat
AppPublisherURL=https://github.com/1ay1/zero
AppSupportURL=https://github.com/1ay1/zero/issues
AppUpdatesURL=https://github.com/1ay1/zero/releases
AppComments=Terminal tabs that survive. Scrollback that stays yours.
; per user: no UAC prompt, nothing outside the user's profile and hive
PrivilegesRequired=lowest
DefaultDirName={userpf}\zero
DisableDirPage=auto
DisableProgramGroupPage=yes
DisableReadyPage=yes
UsePreviousAppDir=yes
LicenseFile=..\..\LICENSE
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
; ConPTY: Windows 10 1809
MinVersion=10.0.17763
ChangesEnvironment=yes
; never close a running zero to install: see the top of this file
CloseApplications=no
RestartApplications=no
UninstallDisplayName=zero
UninstallDisplayIcon={app}\zero.exe
OutputBaseFilename=zero-windows-x86_64-setup
Compression=lzma2/ultra64
SolidCompression=yes
WizardStyle=modern
SetupLogging=yes

[Files]
Source: "{#BinDir}\zero.exe"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{userprograms}\zero"; Filename: "{app}\zero.exe"; WorkingDir: "{%USERPROFILE}"; Comment: "Terminal tabs that survive"

[Registry]
Root: HKCU; Subkey: "Environment"; ValueType: expandsz; ValueName: "Path"; ValueData: "{olddata};{app}"; Check: NeedsAddPath(ExpandConstant('{app}'))

[Run]
Filename: "{app}\zero.exe"; Description: "Open zero now"; WorkingDir: "{%USERPROFILE}"; Flags: postinstall nowait skipifsilent

[UninstallRun]
; the server holds zero.exe (and your windows): stop it before removing it
Filename: "{app}\zero.exe"; Parameters: "kill-server"; Flags: runhidden waituntilterminated; RunOnceId: "KillServer"

[UninstallDelete]
Type: files; Name: "{app}\zero.exe.old-*"
Type: files; Name: "{localappdata}\Microsoft\Windows Terminal\Fragments\zero\zero.json"
Type: dirifempty; Name: "{localappdata}\Microsoft\Windows Terminal\Fragments\zero"
Type: dirifempty; Name: "{app}"

[Code]
const
  WtProfileGuid = '{4c0f7a2e-9d31-4b8e-a6f2-0e5d1c7b3a90}';

function NeedsAddPath(Dir: string): Boolean;
var
  Path: string;
begin
  if not RegQueryStringValue(HKEY_CURRENT_USER, 'Environment', 'Path', Path) then
  begin
    Result := True;
    exit;
  end;
  Result := Pos(';' + Uppercase(Dir) + ';', ';' + Uppercase(Path) + ';') = 0;
end;

procedure RemovePath(Dir: string);
var
  Path, Upper, Needle: string;
  P: Integer;
begin
  if not RegQueryStringValue(HKEY_CURRENT_USER, 'Environment', 'Path', Path) then exit;
  Path := ';' + Path + ';';
  Upper := Uppercase(Path);
  Needle := ';' + Uppercase(Dir) + ';';
  P := Pos(Needle, Upper);
  if P = 0 then exit;
  Delete(Path, P, Length(Needle) - 1);
  if (Length(Path) > 0) and (Path[1] = ';') then Delete(Path, 1, 1);
  if (Length(Path) > 0) and (Path[Length(Path)] = ';') then Delete(Path, Length(Path), 1);
  RegWriteExpandStringValue(HKEY_CURRENT_USER, 'Environment', 'Path', Path);
end;

{ A running zero.exe can't be overwritten, but it can be renamed: set it
  aside (it keeps running), and clear what earlier upgrades set aside. }
procedure SetAsideRunning();
var
  Exe, Old: string;
  Rec: TFindRec;
begin
  if FindFirst(ExpandConstant('{app}\zero.exe.old-*'), Rec) then
  begin
    try
      repeat
        DeleteFile(ExpandConstant('{app}\') + Rec.Name);
      until not FindNext(Rec);
    finally
      FindClose(Rec);
    end;
  end;
  Exe := ExpandConstant('{app}\zero.exe');
  if FileExists(Exe) and not DeleteFile(Exe) then
  begin
    Old := Exe + '.old-' + GetDateTimeString('yyyymmddhhnnss', #0, #0);
    RenameFile(Exe, Old);
  end;
end;

{ Windows Terminal: a "zero" profile, from a fragment (no settings.json
  edit, nothing to undo but the file). }
procedure WriteTerminalProfile();
var
  Dir, Exe, Json: string;
begin
  Dir := ExpandConstant('{localappdata}\Microsoft\Windows Terminal\Fragments\zero');
  Exe := ExpandConstant('{app}\zero.exe');
  StringChangeEx(Exe, '\', '\\', True);
  Json := '{' + #13#10 +
          '  "profiles": [' + #13#10 +
          '    {' + #13#10 +
          '      "guid": "' + WtProfileGuid + '",' + #13#10 +
          '      "name": "zero",' + #13#10 +
          '      "commandline": "\"' + Exe + '\"",' + #13#10 +
          '      "icon": "\u26A1",' + #13#10 +
          '      "startingDirectory": "%USERPROFILE%"' + #13#10 +
          '    }' + #13#10 +
          '  ]' + #13#10 +
          '}' + #13#10;
  if ForceDirectories(Dir) then SaveStringToFile(Dir + '\zero.json', Json, False);
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep = ssInstall then SetAsideRunning();
  if CurStep = ssPostInstall then WriteTerminalProfile();
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usPostUninstall then RemovePath(ExpandConstant('{app}'));
end;
