; The installer's script for Inno Setup. scripts\make_installer.ps1 gathers the files and runs it.
;
; The engine goes in the user's own folder, without an administrator: it writes caches beside its
; assets. Microsoft's compiler may not be given along, so the installer fetches and runs Microsoft's
; own setup when this computer has none; that one asks for an administrator.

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

[Languages]
Name: "en"; MessagesFile: "compiler:Default.isl"

[CustomMessages]
Compiler=C++ compiler (Microsoft Visual Studio Build Tools 2022). Game code needs it. Downloads some GB, asks for an administrator, and accepts Microsoft's license terms
Needed=Needed to make games:
CompilerRuns=Installing Microsoft's C++ compiler. It has a window of its own and may take a while...
CompilerFailed=The C++ compiler was not installed (%1).%n%nMonster Engine is installed and opens, but does not compile game code yet. Run this installer again to try once more.

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"
Name: "compiler"; Description: "{cm:Compiler}"; GroupDescription: "{cm:Needed}"; Check: NeedsCompiler

[InstallDelete]
; An older version's files that this one may not have.
Type: filesandordirs; Name: "{app}\sdk"; Check: IsUpgrade
Type: filesandordirs; Name: "{app}\engine"; Check: IsUpgrade
Type: filesandordirs; Name: "{app}\libs"; Check: IsUpgrade
Type: filesandordirs; Name: "{app}\docs"; Check: IsUpgrade
Type: filesandordirs; Name: "{app}\guide"; Check: IsUpgrade
Type: filesandordirs; Name: "{app}\assets"; Check: IsUpgrade

[Files]
Source: "{#Files}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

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

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep = ssInstall then Upgrade := FileExists(ExpandConstant('{app}\sdk\MonsterEngine.cmake'));
  if (CurStep = ssPostInstall) and WizardIsTaskSelected('compiler') then InstallCompiler;
end;
