[CmdletBinding()]
param([string]$Package,[switch]$Rollback,[switch]$Status,[switch]$Recover,
      [ValidateRange(0,3600)][int]$WaitSeconds=120,
      [string]$InstallRoot='')
$ErrorActionPreference='Stop'
if(-not $InstallRoot){$InstallRoot=Join-Path $env:USERPROFILE 'Apps\VoiceTsf'}
$Principal=New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if($Principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)){throw 'Run updates as the normal interactive user.'}
$Version=[IO.File]::ReadAllText((Join-Path $InstallRoot 'current.version')).TrimEnd("`r","`n")
if($Version -notmatch '^[A-Za-z0-9_-][A-Za-z0-9._-]{0,63}$' -or $Version.EndsWith('.')){throw 'Invalid version pointer.'}
$Updater=Join-Path $InstallRoot ('versions\'+$Version+'\VoiceTsfUpdate.exe')
if($Status){& $Updater --root $InstallRoot status}
elseif($Recover){& $Updater --root $InstallRoot recover}
elseif($Rollback){& $Updater --root $InstallRoot rollback --wait-seconds $WaitSeconds}
elseif($Package){& $Updater --root $InstallRoot apply (Resolve-Path -LiteralPath $Package).Path --wait-seconds $WaitSeconds}
else{throw 'Specify -Package, -Rollback, -Recover or -Status.'}
if($LASTEXITCODE -ne 0){throw 'Update command did not complete. The error above describes rollback or recovery status.'}

if($Package -and -not $Status){
 $Current=[IO.File]::ReadAllText((Join-Path $InstallRoot 'current.version')).Trim()
 & (Join-Path $InstallRoot ("versions\"+$Current+"\VoiceTsfUpdate.exe")) --root $InstallRoot repair-host-access
 if($LASTEXITCODE -ne 0){throw 'Sandboxed host access repair failed.'}
}
