[CmdletBinding()]
param(
    [string]$BuildRoot = (Join-Path (Split-Path -Parent $PSScriptRoot) 'out'),
    [string]$Destination = (Join-Path (Split-Path -Parent $PSScriptRoot) 'dist')
)
$ErrorActionPreference = 'Stop'
$Project = Split-Path -Parent $PSScriptRoot
$BuildRoot = (Resolve-Path -LiteralPath $BuildRoot).Path
$Destination = [IO.Path]::GetFullPath($Destination)
New-Item -ItemType Directory -Force -Path $Destination | Out-Null
$Stage = Join-Path $Destination ([guid]::NewGuid().ToString('N'))
$Package = Join-Path $Stage 'package'
New-Item -ItemType Directory -Path $Stage | Out-Null
try {
    & "$PSScriptRoot\package-release.ps1" -BuildOutput "$BuildRoot\x64" -BuildOutputX86 "$BuildRoot\x86" -Destination $Package
    $Manifest = Get-Content "$Package\release.json" -Raw | ConvertFrom-Json
    foreach ($Item in $Manifest.files.PSObject.Properties) {
        $Hash = (Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $Package $Item.Name)).Hash
        if ($Hash -ne $Item.Value) { throw "Hash mismatch for $($Item.Name)" }
    }
    if (Select-String -LiteralPath "$Package\config.example.toml" -Pattern '^\s*(api_key|access_key|app_key)\s*=(?!\s*""\s*$)') {
        throw 'Remove all example credentials before distribution.'
    }
    New-Item -ItemType Directory -Path "$Stage\scripts","$Stage\licenses","$Stage\docs" | Out-Null
    foreach ($File in 'common','prepare-managed','register-managed','start-managed','update-managed','unregister-managed') {
        Copy-Item -LiteralPath "$PSScriptRoot\$File.ps1" -Destination "$Stage\scripts"
    }
    foreach ($File in 'LICENSE','README.md','CHANGELOG.md','THIRD_PARTY_NOTICES.md') {
        Copy-Item -LiteralPath "$Project\$File" -Destination $Stage
    }
    foreach ($File in 'miniaudio.txt','nlohmann-json.txt','zlib.txt') {
        Copy-Item -LiteralPath "$Project\licenses\$File" -Destination "$Stage\licenses"
    }
    foreach ($File in 'build.md','usage.md') {
        Copy-Item -LiteralPath "$Project\docs\$File" -Destination "$Stage\docs"
    }
    $Zip = Join-Path $Destination "VoiceTSF-v$($Manifest.version)-windows-x64.zip"
    if (Test-Path -LiteralPath $Zip) { throw "Archive already exists: $Zip" }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [IO.Compression.ZipFile]::CreateFromDirectory($Stage,$Zip)
    Write-Output "Created $Zip"
    Get-FileHash -Algorithm SHA256 -LiteralPath $Zip
} finally {
    Remove-Item -LiteralPath $Stage -Recurse -Force
}
