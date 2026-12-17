[CmdletBinding()]
param(
    [string]$Output = (Join-Path (Split-Path -Parent $PSScriptRoot) 'out'),
    [ValidateRange(1,64)][int]$Jobs = 4,
    [string]$DependencyRoot = '',
    [switch]$SkipTests
)
$ErrorActionPreference = 'Stop'
$Output = [IO.Path]::GetFullPath($Output)
$VSWhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$VS = & $VSWhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$VS) { throw 'Install the Visual Studio C++ tools, Windows SDK, CMake and Ninja.' }
$CMake = Join-Path $VS 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin'
if (!(Test-Path "$CMake\ctest.exe")) { throw 'Install the C++ CMake tools for Windows.' }
if ($DependencyRoot) {
    $DependencyRoot = (Resolve-Path -LiteralPath $DependencyRoot).Path
    foreach ($File in 'json\CMakeLists.txt','zlib\CMakeLists.txt','miniaudio\miniaudio.h') {
        if (!(Test-Path (Join-Path $DependencyRoot $File))) { throw "Missing source under DependencyRoot: $File" }
    }
}
foreach ($Arch in 'x64','x86') {
    & "$PSScriptRoot\build-arch.cmd" $VS $Arch "$Output\$Arch" $Jobs $DependencyRoot
    if ($LASTEXITCODE) { throw "Build failed for $Arch." }
}
if (!$SkipTests) {
    & "$CMake\ctest.exe" --test-dir "$Output\x64" --output-on-failure --no-tests=error -j 1
    if ($LASTEXITCODE) { throw 'CTest failed.' }
    & "$Output\x64\VoiceTsfCrossArchTest.exe" "$Output\x86\bootstrap\VoiceTsf32.dll" "$Output\x86\VoiceTsfUpgradeTestDll.dll" "$Output\x86\VoiceTsfCrossArchTest.exe"
    if ($LASTEXITCODE) { throw 'Cross-architecture test failed.' }
}
