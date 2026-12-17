function Assert-WindowsLocalPath {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory = $true)]
        [string]$Path
    )

    if ($Path.StartsWith('\\')) {
        throw 'Registration requires a local Windows path.'
    }
}

function Invoke-VoiceTsfRegsvr32 {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory = $true)]
        [string]$DllPath,
        [switch]$Unregister,
        [ValidateSet('x64','x86')][string]$Architecture='x64'
    )

    $Arguments = @('/s')
    if ($Unregister) {
        $Arguments += '/u'
    }
    $Arguments += "`"$DllPath`""

    # regsvr32 is a GUI-subsystem executable. PowerShell can return before it
    # exits when invoked with &, leaving $LASTEXITCODE unset. Start-Process
    # makes the registration result deterministic.
    $SystemDirectory = if($Architecture -eq 'x86'){'SysWOW64'}else{'System32'}
    $Process = Start-Process `
        -FilePath "$env:SystemRoot\$SystemDirectory\regsvr32.exe" `
        -ArgumentList $Arguments `
        -Wait `
        -PassThru

    if ($Process.ExitCode -ne 0) {
        $Operation = if ($Unregister) { 'unregistration' } else { 'registration' }
        throw "regsvr32 $Operation failed with exit code $($Process.ExitCode). Run regsvr32 without /s to display the Windows error dialog."
    }
}
