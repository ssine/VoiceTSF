#Requires -RunAsAdministrator
[CmdletBinding()]
param([string]$InstallRoot='')
$ErrorActionPreference='Stop'
if(-not $InstallRoot){$InstallRoot=Join-Path $env:USERPROFILE 'Apps\VoiceTsf'}
. (Join-Path $PSScriptRoot 'common.ps1')
Assert-WindowsLocalPath -Path $InstallRoot
if(-not [Environment]::Is64BitProcess){throw 'Use 64-bit PowerShell.'}
if([IO.File]::ReadAllText((Join-Path $InstallRoot 'layout.version')) -ne "1`n"){throw 'Invalid layout.'}
$Dll=Join-Path $InstallRoot 'bootstrap\VoiceTsf.dll'
$Registry='Registry::HKEY_LOCAL_MACHINE\Software\Classes\CLSID\{2B78F506-3DC8-49E3-92D3-DF6EAA2D7C48}\InprocServer32'
$Old=if(Test-Path $Registry){(Get-Item $Registry).GetValue('')}else{$null}
$Version=[IO.File]::ReadAllText((Join-Path $InstallRoot 'current.version')).Trim()
if($Version -notmatch '^[A-Za-z0-9_-][A-Za-z0-9._-]{0,63}$' -or $Version.EndsWith('.')){throw 'Invalid version pointer.'}
$Selected=Join-Path $InstallRoot ('versions\'+$Version)
$Dll32=Join-Path $InstallRoot 'bootstrap\VoiceTsf32.dll'
$Source32=Join-Path $Selected 'bootstrap\VoiceTsf32.dll'
$Registry32='Registry::HKEY_LOCAL_MACHINE\Software\Classes\WOW6432Node\CLSID\{2B78F506-3DC8-49E3-92D3-DF6EAA2D7C48}\InprocServer32'
$Old32=if(Test-Path $Registry32){(Get-Item $Registry32).GetValue('')}else{$null}
# Adding an architecture is a one-time registration operation. Future updates
# keep this loader and move only the shared, atomic version pointer.
if((Test-Path $Source32) -ne (Test-Path (Join-Path $Selected 'VoiceTsfCore32.dll'))){throw 'Incomplete 32-bit host components.'}
if(Test-Path $Source32){
 $Manifest=Get-Content (Join-Path $Selected 'release.json') -Raw|ConvertFrom-Json
 $Expected=$Manifest.files.'bootstrap/VoiceTsf32.dll'
 if(-not $Expected -or (Get-FileHash $Source32 -Algorithm SHA256).Hash.ToLowerInvariant() -ne $Expected){throw '32-bit loader hash mismatch.'}
 $Core32=Join-Path $Selected 'VoiceTsfCore32.dll'
 $CoreHash=$Manifest.files.'VoiceTsfCore32.dll'
 if(-not $CoreHash -or (Get-FileHash $Core32 -Algorithm SHA256).Hash.ToLowerInvariant() -ne $CoreHash){throw '32-bit core hash mismatch.'}
 if(Test-Path $Dll32){
  $StableHash=(Get-FileHash $Dll32 -Algorithm SHA256).Hash.ToLowerInvariant()
  $KnownHash=$StableHash -eq $Expected
  if(-not $KnownHash -and $Old32 -eq $Dll32){
   foreach($Prior in Get-ChildItem (Join-Path $InstallRoot 'versions') -Directory){
    $PriorManifest=Join-Path $Prior.FullName 'release.json'
    if(Test-Path $PriorManifest){
     $PriorInfo=Get-Content $PriorManifest -Raw|ConvertFrom-Json
     if($PriorInfo.loader_abi -eq 1 -and $PriorInfo.files.'bootstrap/VoiceTsf32.dll' -eq $StableHash){$KnownHash=$true;break}
    }
   }
  }
  if(-not $KnownHash){throw 'Existing 32-bit stable loader is not recognized; no files overwritten.'}
 }else{Copy-Item -LiteralPath $Source32 -Destination $Dll32}
 # An already registered stable loader may be mapped; do not overwrite it.
 & (Join-Path $Selected 'VoiceTsfUpdate.exe') --root $InstallRoot repair-host-access
 if($LASTEXITCODE -ne 0){throw 'Host access repair failed.'}
}
try {
 if(Test-Path $Source32){
  Invoke-VoiceTsfRegsvr32 -DllPath $Dll32 -Architecture x86
  if((Get-Item $Registry32).GetValue('') -ne $Dll32){throw '32-bit COM registration verification failed.'}
 }
 Invoke-VoiceTsfRegsvr32 -DllPath $Dll
 if((Get-Item $Registry).GetValue('') -ne $Dll){throw 'Stable COM registration verification failed.'}
}catch{
 $Failure=$_
 # Unregister a newly introduced architecture before restoring previous profiles.
 # Profile/category state is shared, so restore x64 last even if x86 cleanup fails.
 if(-not $Old32 -and (Test-Path $Source32)){
  try{Invoke-VoiceTsfRegsvr32 -DllPath $Dll32 -Architecture x86 -Unregister}catch{Write-Warning ('32-bit cleanup: '+$_)}
 }
 if($Old32 -and (Test-Path $Old32)){try{Invoke-VoiceTsfRegsvr32 -DllPath $Old32 -Architecture x86}catch{Write-Warning ('32-bit registration restore: '+$_)}}
 if($Old -and (Test-Path $Old)){try{Invoke-VoiceTsfRegsvr32 -DllPath $Old}catch{Write-Warning ('64-bit registration restore: '+$_)}}
 throw $Failure
}
Write-Output 'Stable Speech TIP registered. Run start-managed.ps1 as the normal interactive user. Future ABI 1 updates need no registration.'
