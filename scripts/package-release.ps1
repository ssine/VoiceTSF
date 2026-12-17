[CmdletBinding()]
param([Parameter(Mandatory=$true)][string]$BuildOutput,
      [Parameter(Mandatory=$true)][string]$Destination,
      [string]$BuildOutputX86='')
$ErrorActionPreference='Stop'
$ProjectRoot=Split-Path -Parent $PSScriptRoot
$Info=Get-Content (Join-Path $ProjectRoot 'src\build_info.h') -Raw
$Version=[regex]::Match($Info,'kReleaseVersion\[\]\s*=\s*"([^"]+)"').Groups[1].Value
$BuildId=[uint32][regex]::Match($Info,'kBuildId\s*=\s*(\d+)').Groups[1].Value
if(-not $Version -or -not $BuildId){throw 'Cannot read build version.'}
if(Test-Path $Destination){throw 'Use a new empty release destination; published packages are immutable.'}
New-Item -ItemType Directory -Path (Join-Path $Destination 'bootstrap') -Force|Out-Null
$Files=@('VoiceTsf.exe','VoiceTsfCore.dll','VoiceTsfSettings.exe','VoiceTsfPocCtl.exe','VoiceTsfWatchdog.exe','VoiceTsfUpdate.exe','VoiceTsfHistory.exe')
foreach($File in $Files){Copy-Item -LiteralPath (Join-Path $BuildOutput $File) -Destination (Join-Path $Destination $File)}
# CMake multi-configuration builds place bootstrap next to the configuration folder.
$Bootstrap=Join-Path $BuildOutput 'bootstrap'
if(-not(Test-Path (Join-Path $Bootstrap 'VoiceTsf.dll'))){$Bootstrap=Join-Path (Join-Path (Split-Path $BuildOutput) 'bootstrap') (Split-Path $BuildOutput -Leaf)}
foreach($File in @('VoiceTsf.dll','VoiceTsfLauncher.exe')){Copy-Item -LiteralPath (Join-Path $Bootstrap $File) -Destination (Join-Path $Destination ('bootstrap\'+$File));$Files+=('bootstrap/'+$File)}
if($BuildOutputX86){
 foreach($File in @('VoiceTsfCore32.dll','bootstrap/VoiceTsf32.dll')){
  $Source=Join-Path $BuildOutputX86 $File
  if($File -eq 'bootstrap/VoiceTsf32.dll' -and -not(Test-Path $Source)){$Source=Join-Path (Join-Path (Join-Path (Split-Path $BuildOutputX86) 'bootstrap') (Split-Path $BuildOutputX86 -Leaf)) 'VoiceTsf32.dll'}
  $Stream=[IO.File]::OpenRead($Source)
  try{$Reader=New-Object IO.BinaryReader($Stream);$Stream.Position=0x3c;$Offset=$Reader.ReadInt32();$Stream.Position=$Offset;if($Reader.ReadUInt32() -ne 0x4550 -or $Reader.ReadUInt16() -ne 0x014c){throw 'Expected an x86 PE host component.'}}finally{$Stream.Dispose()}
  Copy-Item -LiteralPath $Source -Destination (Join-Path $Destination $File)
  $Files+=$File
 }
}
foreach($File in @('config.example.toml','vocabulary.example.yaml')){Copy-Item -LiteralPath (Join-Path $ProjectRoot $File) -Destination (Join-Path $Destination $File);$Files+=$File}
$Hashes=[ordered]@{}
foreach($File in $Files){$Hashes[$File]=(Get-FileHash -LiteralPath (Join-Path $Destination $File) -Algorithm SHA256).Hash.ToLowerInvariant()}
$Manifest=[ordered]@{schema=1;loader_abi=1;wire_version=2;version=$Version;build_id=$BuildId;files=$Hashes}
[IO.File]::WriteAllText((Join-Path $Destination 'release.json'),($Manifest|ConvertTo-Json -Depth 4)+"`n",(New-Object Text.UTF8Encoding($false)))
Write-Output "Packaged $Version in $Destination (templates only)."
