// Included in the [Code] section of wbsh.iss and wbshterm.iss, which each
// install a wbsh.exe of their own: names an older one that PATH finds first.

function SameFolder(Left, Right: string): Boolean;
begin
  Result := CompareText(RemoveBackslashUnlessRoot(Left), RemoveBackslashUnlessRoot(Right)) = 0;
end;

function InstalledBySetup(AppId, Folder: string): Boolean;
var
  Location: string;
begin
  Result := RegQueryStringValue(HKEY_CURRENT_USER,
      'Software\Microsoft\Windows\CurrentVersion\Uninstall\' + AppId + '_is1',
      'InstallLocation', Location)
    and SameFolder(Location, Folder);
end;

function UpdatesItself(Folder: string): Boolean;
begin
  Result := InstalledBySetup('{F4B7E8C2-3A5D-4E1F-8B92-7D6C5A4E9F12}', Folder)
         or InstalledBySetup('{6E1C9D4A-2F83-4B77-9A16-58C0E7D3B441}', Folder);
end;

function IsOlderCopy(Version: string): Boolean;
var
  Theirs: Int64;
  Ours:   Int64;
begin
  Result := StrToVersion(Version, Theirs) and StrToVersion('{#AppVersion}', Ours)
        and (ComparePackedVersion(Theirs, Ours) < 0);
end;

procedure UpdateOtherCopy;
var
  ResultCode: Integer;
begin
  WizardForm.StatusLabel.Caption := 'Updating the other wbsh...';
  if Exec(ExpandConstant('{app}\wbsh.exe'), '--update', '', SW_HIDE,
          ewWaitUntilTerminated, ResultCode) and (ResultCode = 0) then
    exit;
  SuppressibleMsgBox('The other wbsh could not be updated. Run "wbsh update" in a terminal'
    + ' to see why.', mbError, MB_OK, IDOK);
end;

procedure CheckOtherCopy;
var
  Other:   string;
  Version: string;
  Notice:  string;
begin
  Other := FileSearch('wbsh.exe', GetEnv('PATH'));
  if (Other = '') or SameFolder(ExtractFilePath(Other), ExpandConstant('{app}')) then
    exit;
  if not GetVersionNumbersString(Other, Version) or not IsOlderCopy(Version) then
    exit;

  Notice := 'An older wbsh (' + Version + ') comes first on PATH:' + #13#10#13#10
    + Other + #13#10#13#10 + 'Other terminals start that one when you type "wbsh".';
  if not UpdatesItself(ExtractFilePath(Other)) then
    SuppressibleMsgBox(Notice, mbInformation, MB_OK, IDOK)
  else if SuppressibleMsgBox(Notice + ' Update it now?', mbConfirmation, MB_YESNO, IDNO) = IDYES then
    UpdateOtherCopy;
end;
