#Requires -RunAsAdministrator
[CmdletBinding()]
param([string]$InstallRoot = (Join-Path $env:USERPROFILE 'Apps\VoiceTsf'))
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\common.ps1"
if (![Environment]::Is64BitProcess) { throw 'Use 64-bit PowerShell.' }
Assert-WindowsLocalPath -Path $InstallRoot
if (@(Get-Process VoiceTsf,VoiceTsfWatchdog,VoiceTsfSettings -ErrorAction SilentlyContinue).Count) {
    throw 'Exit VoiceTSF from the tray and close settings before unregistering.'
}
$Root = (Resolve-Path -LiteralPath $InstallRoot).Path
$Clsid = '{2B78F506-3DC8-49E3-92D3-DF6EAA2D7C48}'
$Classes = 'Registry::HKEY_LOCAL_MACHINE\Software\Classes'
$Registered = @{}
foreach ($Arch in 'x86','x64') {
    $Base = if ($Arch -eq 'x86') { "$Classes\WOW6432Node" } else { $Classes }
    $Name = if ($Arch -eq 'x86') { 'VoiceTsf32.dll' } else { 'VoiceTsf.dll' }
    $Key = "$Base\CLSID\$Clsid\InprocServer32"
    if (!(Test-Path $Key)) { continue }
    $Dll = Join-Path $Root "bootstrap\$Name"
    if ((Get-Item $Key).GetValue('') -ne $Dll -or !(Test-Path -LiteralPath $Dll)) {
        throw "Registration does not match this installation ($Arch)."
    }
    $Registered[$Arch] = $Dll
}
foreach ($Arch in 'x86','x64') {
    if ($Registered.ContainsKey($Arch)) {
        Invoke-VoiceTsfRegsvr32 -DllPath $Registered[$Arch] -Architecture $Arch -Unregister
    }
}
# Only clean the current user's entries if they target this exact installation.
$Launcher = Join-Path $Root 'bootstrap\VoiceTsfLauncher.exe'
$RunKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$Entry = Get-ItemProperty -Path $RunKey -Name VoiceTsf -ErrorAction SilentlyContinue
if ($Entry.VoiceTsf -eq ('"' + $Launcher + '" --background')) {
    Remove-ItemProperty -Path $RunKey -Name VoiceTsf
}
$Shortcut = Join-Path ([Environment]::GetFolderPath('Programs')) 'Voice TSF.lnk'
if (Test-Path -LiteralPath $Shortcut) {
    $Shell = New-Object -ComObject WScript.Shell
    if ($Shell.CreateShortcut($Shortcut).TargetPath -eq $Launcher) {
        Remove-Item -LiteralPath $Shortcut
    }
}
Write-Output 'Unregistered. Restart affected apps. Installation files and personal data were kept.'
