[CmdletBinding()]
param([switch]$Quiet,[string]$InstallRoot='')
$ErrorActionPreference='Stop'
if(-not $InstallRoot){$InstallRoot=Join-Path $env:USERPROFILE 'Apps\VoiceTsf'}
$Principal=New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if($Principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)){throw 'Start from the normal interactive user, not administrator.'}
$Version=[IO.File]::ReadAllText((Join-Path $InstallRoot 'current.version')).TrimEnd("`r","`n")
if($Version -notmatch '^[A-Za-z0-9_-][A-Za-z0-9._-]{0,63}$' -or $Version.EndsWith('.')){throw 'Invalid version pointer.'}
& (Join-Path $InstallRoot ('versions\'+$Version+'\VoiceTsfPocCtl.exe')) activate | Out-Null
if($LASTEXITCODE -ne 0){throw 'Speech profile activation failed.'}
$Arguments=if($Quiet){'--background'}else{'--show'}
# Start-Process -Wait tracks the whole descendant tree, including the persistent
# watchdog. Wait only on the short-lived launcher process.
$Process=Start-Process -FilePath (Join-Path $InstallRoot 'bootstrap\VoiceTsfLauncher.exe') -ArgumentList $Arguments -PassThru
if(-not $Process.WaitForExit(15000)){throw 'Launcher did not finish; check data\recovery.log.'}
if($Process.ExitCode -ne 0){throw 'Launcher failed. Check data\recovery.log.'}

Write-Output 'Voice TSF started. Compatible loaded instances can reconnect automatically.'
