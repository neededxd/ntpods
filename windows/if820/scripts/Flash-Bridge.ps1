# SPDX-License-Identifier: MIT
[CmdletBinding(SupportsShouldProcess = $true)]
param(
    [ValidatePattern('^[0-9A-Fa-f]+$')][string]$ExpectedSerial,
    [ValidatePattern('^[0-9A-Fa-f]+$')][string]$BootloaderSerial,
    [Alias('Image')][string]$ImagePath,
    [Alias('Manifest')][string]$ManifestPath,
    [switch]$EnterBootloader,
    [switch]$VerifyOnly
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0
if (-not $VerifyOnly -and (-not $ExpectedSerial -or -not $BootloaderSerial)) {
    throw 'Specify both -ExpectedSerial (application) and -BootloaderSerial (RP2040 disk) for your dongle. They are different identifiers; no flash target is selected by default.'
}
. (Join-Path $PSScriptRoot 'Firmware-FlashHelpers.ps1')
$project = Split-Path -Parent $PSScriptRoot
$customImage = [bool]$ImagePath
if (-not $ImagePath) { $ImagePath = Join-Path $project 'dist\NTPods-IF820-Bridge.uf2' }
if ($customImage -and (-not $ManifestPath -or -not (Test-Path -LiteralPath $ManifestPath -PathType Leaf))) {
    throw 'An explicit image requires its matching -ManifestPath; backup images use backup-manifest.json.'
}
if (-not $ManifestPath) { $ManifestPath = Join-Path $project 'dist\firmware-manifest.json' }
$imagePath = [IO.Path]::GetFullPath($ImagePath)
$manifestPath = [IO.Path]::GetFullPath($ManifestPath)
if ($customImage) {
    $manifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
    if ($null -ne $manifest.PSObject.Properties['device']) {
        if ($null -eq $manifest.device.PSObject.Properties['serial'] -or $manifest.device.serial -ne $ExpectedSerial -or
            $null -eq $manifest.PSObject.Properties['bootloader_serial'] -or $manifest.bootloader_serial -ne $BootloaderSerial) {
            throw 'The backup manifest does not belong to the expected dongle and bootloader serial.'
        }
    }
}
$image = Test-NTPodsBridgeImage -Path $imagePath -ManifestPath $manifestPath
Write-Output ('Validated {0}: {1} blocks, SHA256 {2}' -f $image.File,$image.Blocks,$image.Sha256)
if (-not $image.ManifestVerified) { Write-Output 'No firmware manifest is present; UF2 structure was validated.' }
if ($VerifyOnly) { return }

# The host owns both serial ports. Closing the panel before flashing ensures
# there is no audio session racing a bootloader transition.
if (@(Get-Process -Name 'NTPods-IF820' -ErrorAction SilentlyContinue).Count -gt 0) {
    throw 'Close the NTPods control panel and audio companion before flashing.'
}
$target = Get-NTPodsBootVolume -Serial $BootloaderSerial
if ($null -eq $target -and $EnterBootloader) {
    $pcmPort = Get-NTPodsPcmPort -Serial $ExpectedSerial
    if ($pcmPort) {
        if (-not $PSCmdlet.ShouldProcess("NTPods dongle $ExpectedSerial on $pcmPort", 'Enter RP2040 BOOTSEL using the PCM recovery interface')) { return }
        $serial = New-Object IO.Ports.SerialPort($pcmPort,1200,'None',8,'One')
        try {
            $serial.DtrEnable = $true
            $serial.Open()
            Start-Sleep -Milliseconds 250
        } finally { $serial.Dispose() }
        $deadline = [DateTime]::UtcNow.AddSeconds(15)
        do {
            Start-Sleep -Milliseconds 500
            $target = Get-NTPodsBootVolume -Serial $BootloaderSerial
        } while ($null -eq $target -and [DateTime]::UtcNow -lt $deadline)
    }
}
if ($null -eq $target) {
    throw @"
The expected RP2040 bootloader disk was not found (serial $BootloaderSerial).
For a dongle already running NTPods, close the panel and run FLASH-DONGLE.cmd.
For factory firmware, complete the radio HCI setup with Manage-Dongle.ps1 first,
then use its bootsel action. Alternatively hold the dongle's BOOTSEL pinhole
while inserting it. Do not use a different Pico or an unrelated removable drive.
"@
}
$destination = Join-Path $target.Root $image.File
if (-not $PSCmdlet.ShouldProcess("$destination (USB disk serial $BootloaderSerial)", 'Replace the dongle RP2040 firmware with validated NTPods USB bridge')) { return }

# Check the image and physical target again immediately before the write.
$recheckedImage = Test-NTPodsBridgeImage -Path $imagePath -ManifestPath $manifestPath
if ($recheckedImage.Sha256 -ne $image.Sha256) { throw 'Firmware changed during target selection; retry after the build finishes.' }
$recheckedTarget = Get-NTPodsBootVolume -Serial $BootloaderSerial
if ($null -eq $recheckedTarget -or $recheckedTarget.Root -ne $target.Root -or
    $recheckedTarget.DiskNumber -ne $target.DiskNumber -or $recheckedTarget.UniqueId -ne $target.UniqueId) {
    throw 'USB bootloader identity changed before the write; no firmware was copied.'
}
Copy-Item -LiteralPath $image.Path -Destination $destination -ErrorAction Stop
Write-Output 'Firmware copy completed. The dongle should reboot into the selected firmware.'
if (-not $customImage) {
    Write-Output 'Run OPEN-CONTROLS.cmd, pair the AirPods, and select NTPods IF820 as Windows sound output and input.'
}
