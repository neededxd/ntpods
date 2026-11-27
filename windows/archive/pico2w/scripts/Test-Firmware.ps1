<#
.SYNOPSIS
Checks a pinned UF2's SHA-256, RP2350 family, flash bounds and block integrity.
.EXAMPLE
  .\scripts\Test-Firmware.ps1
.EXAMPLE
  .\scripts\Test-Firmware.ps1 -ManifestPath .\dist\upstream-manifest.json
#>
[CmdletBinding(DefaultParameterSetName = 'Manifest')]
param(
    [Parameter(ParameterSetName = 'Manifest')]
    [string]$ManifestPath,
    [Parameter(Mandatory = $true, ParameterSetName = 'File')][string]$Path,
    [Parameter(Mandatory = $true, ParameterSetName = 'File')][string]$ExpectedSha256
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'Firmware-Common.ps1')
if ($PSCmdlet.ParameterSetName -eq 'Manifest') {
    if (-not $ManifestPath) { $ManifestPath = Join-Path $PSScriptRoot '..\dist\firmware-manifest.json' }
    $artifact = Get-FirmwareArtifact -ManifestPath $ManifestPath
    Test-Uf2Image -Path $artifact.Path -ExpectedSha256 $artifact.Sha256
} else {
    Test-Uf2Image -Path $Path -ExpectedSha256 $ExpectedSha256
}
