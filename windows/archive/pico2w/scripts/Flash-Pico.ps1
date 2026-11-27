<#
.SYNOPSIS
Verifies and copies the packaged firmware to one Pico 2 W in BOOTSEL mode.
.DESCRIPTION
No administrator rights, driver installation or Windows settings changes.
BOOTSEL reports RP2350, which cannot distinguish Pico 2 W from other RP2350
boards. Use this only with your Raspberry Pi Pico 2 W.
.EXAMPLE
  .\scripts\Flash-Pico.ps1 -VerifyOnly
.EXAMPLE
  .\scripts\Flash-Pico.ps1 -Drive E:\ -WhatIf
#>
[CmdletBinding(SupportsShouldProcess = $true, ConfirmImpact = 'Medium')]
param(
    [string]$ManifestPath,
    [string]$Drive,
    [switch]$VerifyOnly
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'Firmware-Common.ps1')
if (-not $ManifestPath) { $ManifestPath = Join-Path $PSScriptRoot '..\dist\firmware-manifest.json' }
$artifact = Get-FirmwareArtifact -ManifestPath $ManifestPath
$verified = Test-Uf2Image -Path $artifact.Path -ExpectedSha256 $artifact.Sha256
Write-Host "Verified $($artifact.File): $($verified.ImageBlocks) RP2350 image blocks, SHA-256 $($verified.Sha256)." -ForegroundColor Green
if ($VerifyOnly) { return $verified }

$target = Select-PicoBootDrive -Candidates @(Get-PicoBootDrives) -Drive $Drive
Write-Host "Target: $($target.Root) ($($target.VolumeLabel)), RP2350 BOOTSEL. Use only a Raspberry Pi Pico 2 W."
$destination = Join-Path $target.Root $artifact.File
if (-not $PSCmdlet.ShouldProcess($target.Root, "Flash $($artifact.File) to the Pico 2 W")) { return }

# Recheck identity immediately before the write, in case the device changed
# while the firmware was being verified or a confirmation prompt was open.
$null = Select-PicoBootDrive -Candidates @(Get-PicoBootDrives) -Drive $target.Root
$null = Test-Uf2Image -Path $artifact.Path -ExpectedSha256 $artifact.Sha256
try {
    Copy-Item -LiteralPath $artifact.Path -Destination $destination -ErrorAction Stop
} catch {
    throw "The USB copy did not complete normally. A reboot during copying can disconnect the drive; success has not been confirmed. Reconnect in BOOTSEL and retry if the USB headset does not appear. Details: $_"
}
Write-Host 'Firmware transfer completed. The RP2350 drive normally disappears as the board restarts.' -ForegroundColor Green
Write-Host 'Pair your AirPods with the dongle, then choose its USB headset for sound output and microphone input.'
Write-Host 'The transfer alone does not verify Bluetooth pairing or audio; follow the hardware checks in README.md.'
