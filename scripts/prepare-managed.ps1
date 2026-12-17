[CmdletBinding()]
param([Parameter(Mandatory=$true)][string]$Package,
      [string]$InstallRoot='',
      [switch]$SurfacePen)
$ErrorActionPreference='Stop'
if(-not $InstallRoot){$InstallRoot=Join-Path $env:USERPROFILE 'Apps\VoiceTsf'}
$Package=(Resolve-Path -LiteralPath $Package).Path
if(Test-Path (Join-Path $InstallRoot 'layout.version')){throw 'Managed installation already exists. Use update-managed.ps1.'}
if(@(Get-Process VoiceTsf,VoiceTsfWatchdog,VoiceTsfSettings -ErrorAction SilentlyContinue).Count){throw 'Finish dictation and exit the old Voice TSF service and settings before initial migration.'}
& (Join-Path $Package 'VoiceTsfUpdate.exe') --root $InstallRoot stage $Package
if($LASTEXITCODE -ne 0){throw 'Package validation/staging failed.'}
$Manifest=Get-Content (Join-Path $Package 'release.json') -Raw|ConvertFrom-Json
$Stage=Join-Path (Join-Path $InstallRoot 'versions') $Manifest.version
New-Item -ItemType Directory -Path (Join-Path $InstallRoot 'bootstrap'),(Join-Path $InstallRoot 'data') -Force|Out-Null
$BootstrapFiles=@('VoiceTsf.dll','VoiceTsfLauncher.exe')
if(Test-Path (Join-Path $Stage 'bootstrap\VoiceTsf32.dll')){$BootstrapFiles+='VoiceTsf32.dll'}
foreach($File in $BootstrapFiles){
 $Target=Join-Path $InstallRoot ('bootstrap\'+$File)
 if(Test-Path $Target){
  if((Get-FileHash $Target).Hash -ne (Get-FileHash (Join-Path $Stage ('bootstrap\'+$File))).Hash){throw 'Existing bootstrap differs; no files overwritten.'}
 }else{Copy-Item -LiteralPath (Join-Path $Stage ('bootstrap\'+$File)) -Destination $Target}
}
foreach($Pair in @(@('config.toml','config.example.toml'),@('vocabulary.yaml','vocabulary.example.yaml'))){
 $Target=Join-Path $InstallRoot ('data\'+$Pair[0])
 if(-not(Test-Path $Target)){Copy-Item -LiteralPath (Join-Path $Stage $Pair[1]) -Destination $Target}
}
$Utf8=New-Object Text.UTF8Encoding($false)
[IO.File]::WriteAllText((Join-Path $InstallRoot 'current.version'),$Manifest.version+"`n",$Utf8)
# Marker is last: an incomplete preparation is never recognized as installed.
[IO.File]::WriteAllText((Join-Path $InstallRoot 'layout.version'),"1`n",$Utf8)
& (Join-Path $Stage 'VoiceTsfUpdate.exe') --root $InstallRoot repair-host-access
if($LASTEXITCODE -ne 0){throw 'Sandboxed host access preparation failed.'}
Write-Output 'Prepared. Register the stable shim once using register-managed.ps1, then run start-managed.ps1 as the normal user.'
