[CmdletBinding(SupportsShouldProcess = $true)]
param(
    [ValidateSet('inspect','bootloaders','backup','bootsel','flash-hci','restore-radio','restore-probe','validate-uf2')]
    [string]$Action = 'inspect',
    [ValidatePattern('^[0-9A-Fa-f]+$')][string]$Serial,
    [string]$Manifest,
    [string]$Image
)
$ErrorActionPreference = 'Stop'
if ($Action -notin @('bootloaders','validate-uf2') -and -not $Serial) {
    throw 'Specify -Serial for the intended factory probe. No hardware target is selected by default.'
}
$projectRoot = Split-Path -Parent $PSScriptRoot
$python = Join-Path $projectRoot 'tools\ezurio\venv\Scripts\python.exe'
if (-not (Test-Path -LiteralPath $python -PathType Leaf)) {
    throw 'Missing project-local Ezurio Python environment. Run scripts\Setup-DongleTools.ps1 first.'
}
$arguments = @((Join-Path $PSScriptRoot 'dongle_admin.py'), $Action)
if ($Serial) { $arguments += @('--serial', $Serial) }
if ($Manifest) { $arguments += @('--manifest', $Manifest) }
if ($Image) { $arguments += @('--image', $Image) }
if ($Action -notin @('inspect','bootloaders','validate-uf2')) {
    if (-not $PSCmdlet.ShouldProcess("Ezurio dongle $Serial", $Action)) { $arguments += '--dry-run' }
}
& $python @arguments
if ($LASTEXITCODE -ne 0) { throw "Dongle operation failed (exit $LASTEXITCODE)." }
