[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
try {
    $project = Split-Path -Parent $PSScriptRoot
    $exe = Join-Path $project 'dist\winui\ntpods-winui.exe'
    if (-not (Test-Path -LiteralPath $exe)) { throw 'The built NTPods app is missing. Complete the build and staging steps first.' }
    # The requested app window is visible; its launching PowerShell console is hidden.
    Start-Process -FilePath $exe -ArgumentList '--show' -WorkingDirectory (Split-Path -Parent $exe) | Out-Null
} catch {
    Add-Type -AssemblyName System.Windows.Forms
    [void][Windows.Forms.MessageBox]::Show($_.Exception.Message, 'NTPods', 'OK', 'Error')
    exit 1
}
