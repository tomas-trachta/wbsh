; wbshterm installer -- Inno Setup 6.
; Per-user install, no UAC. Ships wbsh.exe alongside the terminal: the
; terminal looks for the shell next to itself first, so an install of
; wbshterm is usable on its own without a separate wbsh install.
; Driven by installer\build.ps1, which stages payload into stage-wbshterm\
; (x64) or stage-wbshterm-<arch>\ and passes /DArch=<arch> for any other
; architecture.

#ifndef AppVersion
#define AppVersion "1.3.3"
#endif

#ifndef Arch
#define Arch "x64"
#endif

#ifndef StageDir
#if Arch == "x64"
#define StageDir "stage-wbshterm"
#else
#define StageDir "stage-wbshterm-" + Arch
#endif
#endif

#if Arch == "x64"
#define ArchAllowed "x64compatible"
#else
#define ArchAllowed Arch
#endif

[Setup]
; Stable per-product GUID -- distinct from wbsh's, so the two install and
; uninstall independently. Do not reuse or regenerate it.
AppId={{6E1C9D4A-2F83-4B77-9A16-58C0E7D3B441}
AppName=wbshterm
AppVersion={#AppVersion}
AppPublisher=Tomas Trachta
LicenseFile=..\LICENSE
DefaultDirName={localappdata}\Programs\wbshterm
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed={#ArchAllowed}
ArchitecturesInstallIn64BitMode={#ArchAllowed}
OutputDir=output
OutputBaseFilename=wbshterm-setup-{#Arch}
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
UninstallDisplayName=wbshterm
UninstallDisplayIcon={app}\wbshterm.exe
SetupIconFile=wbshterm.ico
ChangesEnvironment=yes
ChangesAssociations=yes

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "Create a desktop shortcut"; GroupDescription: "Integration:"
Name: "addtopath";   Description: "Add wbshterm to the user PATH"; GroupDescription: "Integration:"; Flags: unchecked
Name: "explorer";    Description: "Add ""Open wbshterm here"" to the Explorer right-click menu"; GroupDescription: "Integration:"
Name: "newwindowkey"; Description: "Open a window the moment Ctrl+Alt+T is pressed (a small listener starts at sign-in)"; GroupDescription: "Integration:"

[Files]
Source: "{#StageDir}\wbshterm.exe";      DestDir: "{app}"; Flags: ignoreversion
; The shell the terminal hosts. Bundled so wbshterm works on its own; an
; existing wbsh install elsewhere is left alone.
Source: "{#StageDir}\wbsh.exe";          DestDir: "{app}"; Flags: ignoreversion
Source: "{#StageDir}\wbshterm-here.cmd"; DestDir: "{app}"; Flags: ignoreversion
; Visual C++ runtime DLLs, staged app-local by build.ps1.
Source: "{#StageDir}\wbshsdk.dll";        DestDir: "{app}"; Flags: ignoreversion
Source: "{#StageDir}\msvcp140.dll";      DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "{#StageDir}\vcruntime140.dll";  DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "{#StageDir}\vcruntime140_1.dll"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
; Microsoft's current ConPTY (MIT, see wbshterm\conpty). Optional: without it
; wbshterm uses the pseudoconsole built into Windows, which is far slower.
Source: "{#StageDir}\conpty.dll";         DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "{#StageDir}\OpenConsole.exe";    DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist

[Dirs]
; Where a third-party util goes. Created empty so there is somewhere
; obvious to drop one; see sdk/README.md.
Name: "{app}\plugins"

[Icons]
; Ctrl+Alt+T is the Linux desktop's terminal key. With no window running,
; the listener answers it at once; without the listener the Start Menu
; shortcut carries the key instead, which Explorer takes about three
; seconds to answer. A running window catches the key itself before either.
Name: "{userprograms}\wbshterm"; Filename: "{app}\wbshterm.exe"; WorkingDir: "%USERPROFILE%"; Tasks: newwindowkey
Name: "{userprograms}\wbshterm"; Filename: "{app}\wbshterm.exe"; WorkingDir: "%USERPROFILE%"; HotKey: "Ctrl+Alt+T"; Tasks: not newwindowkey
Name: "{userdesktop}\wbshterm";  Filename: "{app}\wbshterm.exe"; WorkingDir: "%USERPROFILE%"; Tasks: desktopicon

[Run]
; The copy `wbsh setup claude-code` made, when there is one, moves to this version.
Filename: "{app}\wbsh.exe"; Parameters: "--setup claude-code --refresh"; Flags: runhidden
Filename: "{app}\wbshterm.exe"; Parameters: "--listen"; Flags: nowait; Tasks: newwindowkey
Filename: "{app}\wbshterm.exe"; Description: "Open wbshterm now"; \
  WorkingDir: "%USERPROFILE%"; Flags: nowait postinstall skipifsilent

[Registry]
; --- PATH -- HKCU\Environment\Path append. {olddata} is the previous string. ---
Root: HKCU; Subkey: "Environment"; ValueType: expandsz; ValueName: "Path"; \
  ValueData: "{olddata};{app}"; Check: NeedsAddPath('{app}'); Tasks: addtopath

; --- "Open wbshterm here" -- folder background (right-click empty space). ---
Root: HKCU; Subkey: "Software\Classes\Directory\Background\shell\wbshterm"; \
  ValueType: string; ValueName: ""; ValueData: "Open wbsh&term here"; \
  Tasks: explorer; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\Classes\Directory\Background\shell\wbshterm"; \
  ValueType: string; ValueName: "Icon"; ValueData: """{app}\wbshterm.exe"""; \
  Tasks: explorer
Root: HKCU; Subkey: "Software\Classes\Directory\Background\shell\wbshterm\command"; \
  ValueType: string; ValueName: ""; ValueData: """{app}\wbshterm-here.cmd"" ""%V"""; \
  Tasks: explorer; Flags: uninsdeletekey

; --- "Open wbshterm here" -- folder itself (right-click on a folder icon). ---
Root: HKCU; Subkey: "Software\Classes\Directory\shell\wbshterm"; \
  ValueType: string; ValueName: ""; ValueData: "Open wbsh&term here"; \
  Tasks: explorer; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\Classes\Directory\shell\wbshterm"; \
  ValueType: string; ValueName: "Icon"; ValueData: """{app}\wbshterm.exe"""; \
  Tasks: explorer
Root: HKCU; Subkey: "Software\Classes\Directory\shell\wbshterm\command"; \
  ValueType: string; ValueName: ""; ValueData: """{app}\wbshterm-here.cmd"" ""%1"""; \
  Tasks: explorer; Flags: uninsdeletekey

; --- The new-window key's listener, started at sign-in. ---
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; \
  ValueType: string; ValueName: "wbshterm"; ValueData: """{app}\wbshterm.exe"" --listen"; \
  Tasks: newwindowkey; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; \
  ValueType: none; ValueName: "wbshterm"; Tasks: not newwindowkey; Flags: deletevalue

[UninstallRun]
; Takes the copy below out of Claude Code's settings again.
Filename: "{app}\wbsh.exe"; Parameters: "--setup claude-code --undo"; RunOnceId: "ClaudeCode"; \
  Flags: runhidden

[UninstallDelete]
Type: filesandordirs; Name: "{app}\agents"
; Files of running copies that `wbsh update` moved aside.
Type: files; Name: "{app}\*.old*"
; The settings file and any themes the user made are theirs: only the
; example this installer's build wrote is removed with the program.
Type: files; Name: "{userappdata}\wbshterm\themes\example.conf.txt"

[Code]
const
  WM_CLOSE = $0010;
  ListenerClass = 'wbshtermListener';

// A running listener keeps wbshterm.exe open; it is asked to quit, and
// given two seconds to, before the file is replaced or removed.
procedure StopListener;
var
  Listener: HWND;
  Waited:   Integer;
begin
  Listener := FindWindowByClassName(ListenerClass);
  if Listener = 0 then exit;
  PostMessage(Listener, WM_CLOSE, 0, 0);
  Waited := 0;
  while (FindWindowByClassName(ListenerClass) <> 0) and (Waited < 2000) do
  begin
    Sleep(50);
    Waited := Waited + 50;
  end;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  StopListener;
  Result := '';
end;

function InitializeUninstall(): Boolean;
begin
  StopListener;
  Result := True;
end;

function NeedsAddPath(Param: string): Boolean;
var
  OrigPath: string;
  Expanded: string;
begin
  if not RegQueryStringValue(HKEY_CURRENT_USER, 'Environment', 'Path', OrigPath) then
  begin
    Result := True;
    exit;
  end;
  Expanded := ExpandConstant(Param);
  Result := Pos(';' + Lowercase(Expanded) + ';',
                ';' + Lowercase(OrigPath)  + ';') = 0;
end;

procedure RemoveFromPath(Path: string);
var
  CurPath: string;
  Wrapped: string;
  Lower:   string;
  Idx:     Integer;
begin
  if not RegQueryStringValue(HKEY_CURRENT_USER, 'Environment', 'Path', CurPath) then
    exit;
  Wrapped := ';' + CurPath + ';';
  Lower   := Lowercase(Wrapped);
  Idx := Pos(';' + Lowercase(Path) + ';', Lower);
  if Idx = 0 then exit;
  Delete(Wrapped, Idx, Length(Path) + 1);
  if (Length(Wrapped) > 0) and (Wrapped[1] = ';') then
    Delete(Wrapped, 1, 1);
  if (Length(Wrapped) > 0) and (Wrapped[Length(Wrapped)] = ';') then
    Delete(Wrapped, Length(Wrapped), 1);
  RegWriteExpandStringValue(HKEY_CURRENT_USER, 'Environment', 'Path', Wrapped);
end;

#include "other-copy.iss"

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep = ssPostInstall then
    CheckOtherCopy;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usPostUninstall then
    RemoveFromPath(ExpandConstant('{app}'));
end;
