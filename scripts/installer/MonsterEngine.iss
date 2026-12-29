; The installer's script for Inno Setup. scripts\make_installer.ps1 gathers the files and runs it.
;
; The engine goes in the user's own folder, without an administrator: it writes caches beside its
; assets. Microsoft's compiler may not be given along, so the installer fetches and runs Microsoft's
; own setup when this computer has none; that one asks for an administrator.
;
; The hub updates the engine with it too (tools/editor/hub/Update.cpp): /UPDATE opens the hub at the
; end, whether it worked or not, and leaves the compiler alone.

[Setup]
AppId={{6F0B7C5E-0D0B-4C39-9B1D-6B0C6E5B7A41}
AppName=Monster Engine
AppVersion={#Version}
AppVerName=Monster Engine {#Version}
AppPublisher=Monster Engine Team
AppPublisherURL=https://github.com/Monster-Engine-Team/Monster-Engine
DefaultDirName={localappdata}\Programs\Monster Engine
DefaultGroupName=Monster Engine
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
OutputDir={#Out}
OutputBaseFilename=MonsterEngine-{#Version}-Setup
SetupIconFile={#Files}\monster.ico
UninstallDisplayIcon={app}\monster.ico
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
; Windows would end an editor with an unsaved scene: PrepareToInstall closes what may be closed.
CloseApplications=no

[Languages]
Name: "en"; MessagesFile: "compiler:Default.isl"

[CustomMessages]
Compiler=C++ compiler (Microsoft Visual Studio Build Tools 2022). Game code needs it. Downloads some GB, asks for an administrator, and accepts Microsoft's license terms
Needed=Needed to make games:
CompilerRuns=Installing Microsoft's C++ compiler. It has a window of its own and may take a while...
EditorOpen=The Monster Engine editor is open. Save your work, close it, and try again.
ProgramOpen=%1 is still running. Close it and try again.
CompilerFailed=The C++ compiler was not installed (%1).%n%nMonster Engine is installed and opens, but does not compile game code yet. Run this installer again to try once more.

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"
Name: "compiler"; Description: "{cm:Compiler}"; GroupDescription: "{cm:Needed}"; Check: NeedsCompiler

[InstallDelete]
; Copied last, so that an MCP client cannot start it again halfway.
Type: files; Name: "{app}\monster_mcp.exe"
; An older version's files that this one may not have.
Type: filesandordirs; Name: "{app}\sdk"; Check: IsUpgrade
Type: filesandordirs; Name: "{app}\engine"; Check: IsUpgrade
Type: filesandordirs; Name: "{app}\libs"; Check: IsUpgrade
Type: filesandordirs; Name: "{app}\docs"; Check: IsUpgrade
Type: filesandordirs; Name: "{app}\guide"; Check: IsUpgrade
Type: filesandordirs; Name: "{app}\assets"; Check: IsUpgrade

[Files]
Source: "{#Files}\*"; DestDir: "{app}"; Excludes: "\monster_mcp.exe"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#Files}\monster_mcp.exe"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
; Minimized: only the console, until the hub lets it go.
Name: "{group}\Monster Engine"; Filename: "{app}\monster_hub.exe"; WorkingDir: "{app}"; IconFilename: "{app}\monster.ico"; Flags: runminimized
Name: "{autodesktop}\Monster Engine"; Filename: "{app}\monster_hub.exe"; WorkingDir: "{app}"; IconFilename: "{app}\monster.ico"; Flags: runminimized; Tasks: desktopicon

[Run]
Filename: "{app}\monster_hub.exe"; WorkingDir: "{app}"; Description: "{cm:LaunchProgram,Monster Engine}"; Flags: nowait postinstall skipifsilent runminimized

[UninstallDelete]
; What the programs wrote: caches, logs and window layouts.
Type: filesandordirs; Name: "{app}\cache\derived"
Type: dirifempty; Name: "{app}\cache"
Type: files; Name: "{app}\logs\engine*.log"
Type: dirifempty; Name: "{app}\logs"
Type: files; Name: "{app}\assets\imgui*.ini"
Type: dirifempty; Name: "{app}\assets"
Type: dirifempty; Name: "{app}"

[Code]
const
  BuildTools = 'https://aka.ms/vs/17/release/vs_buildtools.exe';
  Parts = '--add Microsoft.VisualStudio.Workload.VCTools' +
          ' --add Microsoft.VisualStudio.Component.VC.Tools.x86.x64' +
          ' --add Microsoft.VisualStudio.Component.VC.14.44.17.14.x86.x64' +
          ' --add Microsoft.VisualStudio.Component.VC.CMake.Project' +
          ' --add Microsoft.VisualStudio.Component.Windows11SDK.26100';

// As FindToolchain in tools/editor/src/Toolchain.cpp: a Visual Studio 2022 with CMake and the
// engine's compiler.
function FindsCompiler: Boolean;
var
  Where, List: String;
  Lines: TArrayOfString;
  Code, I: Integer;
  Found: TFindRec;
begin
  Result := False;
  Where := ExpandConstant('{commonpf32}\Microsoft Visual Studio\Installer\vswhere.exe');
  List := ExpandConstant('{tmp}\vs.txt');
  if not FileExists(Where) then Exit;
  if not Exec(ExpandConstant('{cmd}'), '/C ""' + Where + '" -nologo -utf8 -products * -version [17.0,18.0)' +
      ' -requires Microsoft.VisualStudio.Component.VC.CMake.Project -property installationPath > "' + List + '""',
      '', SW_HIDE, ewWaitUntilTerminated, Code) then Exit;
  if not LoadStringsFromFile(List, Lines) then Exit;
  for I := 0 to GetArrayLength(Lines) - 1 do
    if (Trim(Lines[I]) <> '') and FindFirst(Trim(Lines[I]) + '\VC\Tools\MSVC\14.44*', Found) then begin
      FindClose(Found);
      Result := True;
    end;
end;

var
  Asked, Has, Upgrade: Boolean;

function IsUpdate: Boolean;
var
  I: Integer;
begin
  Result := False;
  for I := 1 to ParamCount do
    if CompareText(ParamStr(I), '/UPDATE') = 0 then Result := True;
end;

// The folder has an engine that this installer put there: nothing of the user's is in its folders.
function IsUpgrade: Boolean;
begin
  Result := Upgrade;
end;

function NeedsCompiler: Boolean;
begin
  if not Asked then Has := FindsCompiler;
  Asked := True;
  Result := not Has;
end;

procedure InstallCompiler;
var
  Code: Integer;
  Why: String;
begin
  WizardForm.StatusLabel.Caption := CustomMessage('CompilerRuns');
  WizardForm.FilenameLabel.Caption := '';
  Why := '';
  try
    DownloadTemporaryFile(BuildTools, 'vs_buildtools.exe', '', nil);
    if not ShellExec('runas', ExpandConstant('{tmp}\vs_buildtools.exe'), '--passive --wait --norestart ' + Parts,
        '', SW_SHOW, ewWaitUntilTerminated, Code) then
      Why := SysErrorMessage(Code)
    else if not FindsCompiler then
      Why := 'code ' + IntToStr(Code);
  except
    Why := GetExceptionMessage;
  end;
  if Why <> '' then
    SuppressibleMsgBox(FmtMessage(CustomMessage('CompilerFailed'), [Why]), mbError, MB_OK, IDOK);
end;

// A program that runs cannot be written to.
function Runs(Name: String): Boolean;
var
  Stream: TFileStream;
begin
  Result := False;
  if not FileExists(ExpandConstant('{app}\') + Name) then Exit;
  try
    Stream := TFileStream.Create(ExpandConstant('{app}\') + Name, fmOpenReadWrite);
    Stream.Free;
  except
    Result := True;
  end;
end;

// Those of the folder being written to, not of another copy of the engine.
procedure EndProgram(Name: String);
var
  Service, Found, One: Variant;
  I: Integer;
begin
  try
    Service := CreateOleObject('WbemScripting.SWbemLocator');
    Service := Service.ConnectServer('.', 'root\cimv2');
    Found := Service.ExecQuery('SELECT * FROM Win32_Process WHERE Name = "' + Name + '"');
    for I := 0 to Found.Count - 1 do begin
      One := Found.ItemIndex(I);
      if not VarIsNull(One.ExecutablePath) then
        if CompareText(One.ExecutablePath, ExpandConstant('{app}\') + Name) = 0 then One.Terminate(0);
    end;
  except
    Log('Cannot end ' + Name + ': ' + GetExceptionMessage);
  end;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  Names: array of String;
  I, Tries: Integer;
begin
  Result := '';
  Tries := 0;
  while Runs('monster_editor.exe') and (Tries < 8) do begin
    Sleep(250);
    Tries := Tries + 1;
  end;
  if Tries = 8 then begin
    Result := CustomMessage('EditorOpen');
    Exit;
  end;
  // Neither has anything to save. The hub that started this is ending by itself.
  Names := ['monster_hub.exe', 'monster_mcp.exe'];
  for I := 0 to GetArrayLength(Names) - 1 do begin
    Tries := 0;
    while Runs(Names[I]) and (Tries < 40) do begin
      if Tries mod 10 = 5 then EndProgram(Names[I]);
      Sleep(250);
      Tries := Tries + 1;
    end;
    if Tries = 40 then begin
      Result := FmtMessage(CustomMessage('ProgramOpen'), [Names[I]]);
      Exit;
    end;
  end;
end;

procedure DeinitializeSetup;
var
  Code: Integer;
begin
  if IsUpdate then
    Exec(ExpandConstant('{param:DIR}\monster_hub.exe'), '', ExpandConstant('{param:DIR}'),
      SW_SHOWMINNOACTIVE, ewNoWait, Code);
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep = ssInstall then Upgrade := FileExists(ExpandConstant('{app}\sdk\MonsterEngine.cmake'));
  if (CurStep = ssPostInstall) and WizardIsTaskSelected('compiler') and not IsUpdate then InstallCompiler;
end;
