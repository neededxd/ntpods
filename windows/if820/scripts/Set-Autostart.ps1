# SPDX-License-Identifier: GPL-3.0-only
# Current-user Startup shortcut only. No service, elevation or registry changes.
[CmdletBinding(SupportsShouldProcess = $true)]
param([ValidateSet('Install', 'Remove', 'Verify')][string]$Action = 'Verify')

Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'
$project = Split-Path -Parent $PSScriptRoot
$panelPath = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot 'Open-Controls.ps1'))
$hostPath = Join-Path $project 'dist\NTPods-IF820.exe'
$powershellPath = Join-Path ([Environment]::GetFolderPath('System')) 'WindowsPowerShell\v1.0\powershell.exe'
$startupFolder = [Environment]::GetFolderPath('Startup')
if ([string]::IsNullOrWhiteSpace($startupFolder)) { throw 'The current user has no Windows Startup folder.' }
$shortcutPath = Join-Path $startupFolder 'NTPods IF820.lnk'
$arguments = '-NoProfile -STA -ExecutionPolicy Bypass -WindowStyle Hidden -File "' + $panelPath + '" -StartMinimized'
$description = 'Start NTPods IF820 audio and controls for the current user.'

$shell = $null
$shortcut = $null
try {
    $exists = Test-Path -LiteralPath $shortcutPath -PathType Leaf
    $shortcutMatches = $false
    if ($exists) {
        $shell = New-Object -ComObject WScript.Shell
        $shortcut = $shell.CreateShortcut($shortcutPath)
        $shortcutMatches = ($shortcut.TargetPath -ieq $powershellPath -and $shortcut.Arguments -ceq $arguments -and
            $shortcut.WorkingDirectory -ieq $project -and $shortcut.WindowStyle -eq 7)
    }
    if ($Action -eq 'Verify') {
        [PSCustomObject]@{ Installed = $shortcutMatches; Exists = $exists; Shortcut = $shortcutPath; Target = $powershellPath; Arguments = $arguments }
        return
    }
    if ($exists -and -not $shortcutMatches) {
        throw "The Startup file '$shortcutPath' has different contents. Refusing to overwrite or remove an unrelated shortcut."
    }
    if ($Action -eq 'Remove') {
        if (-not $exists) { Write-Output 'NTPods IF820 automatic startup is already disabled.'; return }
        if ($PSCmdlet.ShouldProcess($shortcutPath, 'Remove the current-user NTPods IF820 Startup shortcut')) {
            [void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($shortcut)
            $shortcut = $null
            Remove-Item -LiteralPath $shortcutPath
            Write-Output 'NTPods IF820 automatic startup disabled. The running panel is unchanged.'
        }
        return
    }
    foreach ($required in @($panelPath, $hostPath, $powershellPath)) {
        if (-not (Test-Path -LiteralPath $required -PathType Leaf)) { throw "Required file missing: $required" }
    }
    if ($shortcutMatches) { Write-Output 'NTPods IF820 automatic startup is already enabled for this folder.'; return }
    if ($PSCmdlet.ShouldProcess($shortcutPath, 'Create a current-user shortcut that starts the panel minimized at sign-in')) {
        if (-not (Test-Path -LiteralPath $startupFolder -PathType Container)) { [void](New-Item -ItemType Directory -Path $startupFolder) }
        $shell = New-Object -ComObject WScript.Shell
        $shortcut = $shell.CreateShortcut($shortcutPath)
        $shortcut.TargetPath = $powershellPath
        $shortcut.Arguments = $arguments
        $shortcut.WorkingDirectory = $project
        $shortcut.Description = $description
        $shortcut.WindowStyle = 7
        $shortcut.IconLocation = $powershellPath + ',0'
        $shortcut.Save()
        Write-Output 'NTPods IF820 will start minimized at your next Windows sign-in. No administrator access is required.'
    }
} finally {
    if ($null -ne $shortcut) { [void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($shortcut) }
    if ($null -ne $shell) { [void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($shell) }
}
