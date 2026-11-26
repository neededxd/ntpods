[CmdletBinding(SupportsShouldProcess = $true)]
param(
    [Parameter(Mandatory=$true)][string]$Image,
    [Parameter(Mandatory=$true)][ValidatePattern('^[0-9A-Fa-f]+$')][string]$BootloaderSerial,
    [Parameter(Mandatory=$true)][ValidatePattern('^[0-9A-Fa-f]{64}$')][string]$ExpectedSha256,
    [switch]$RamOnly,
    [switch]$VerifyOnly
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'Firmware-FlashHelpers.ps1')
$imageFile = Get-Item -LiteralPath $Image -ErrorAction Stop
if ($imageFile.PSIsContainer) { throw 'Expected an image file.' }
$bytes = [IO.File]::ReadAllBytes($imageFile.FullName)
if ($bytes.Length -eq 0 -or $bytes.Length % 512 -ne 0) { throw 'Invalid UF2 length.' }
$count = [uint32]($bytes.Length / 512)
$lastEnd = [uint64]0
for ($i = 0; $i -lt $count; $i++) {
    $offset = $i * 512
    $values = @(0,4,8,12,16,20,24,28,508 | ForEach-Object { [BitConverter]::ToUInt32($bytes, $offset + $_) })
    if ($values[0] -ne 0x0A324655 -or $values[1] -ne [Convert]::ToUInt32('9E5D5157',16) -or
        $values[8] -ne 0x0AB16F30 -or $values[2] -ne 0x2000 -or
        $values[7] -ne [Convert]::ToUInt32('E48BFF56',16)) { throw 'Invalid RP2040 UF2 block.' }
    if ($values[4] -ne 256 -or $values[5] -ne $i -or $values[6] -ne $count) { throw 'Invalid UF2 payload or ordering.' }
    $address = [uint64]$values[3]
    $lower = [uint64]0x10000000
    $upper = [uint64]0x10200000
    if ($RamOnly) { $lower = [uint64]0x20000000; $upper = [uint64]0x20042000 }
    if ($address % 256 -ne 0 -or $address -lt $lower -or ($address + 256) -gt $upper -or
        ($i -gt 0 -and $address -lt $lastEnd)) { throw 'UF2 address is outside the selected memory or overlaps.' }
    $lastEnd = $address + 256
}
if ((Get-FileHash -LiteralPath $imageFile.FullName -Algorithm SHA256).Hash -ne $ExpectedSha256) {
    throw 'Recovery image hash mismatch.'
}
if ($VerifyOnly) { Write-Output "Verified $count RP2040 UF2 blocks and SHA256."; return }
$target = Get-NTPodsBootVolume -Serial $BootloaderSerial
if ($null -eq $target) { throw 'The expected RP2040 BOOTSEL USB disk was not found.' }
$destination = Join-Path $target.Root $imageFile.Name
$action = 'Restore verified RP2040 flash backup'
if ($RamOnly) { $action = 'Load temporary read-only backup utility into RP2040 RAM' }
if (-not $PSCmdlet.ShouldProcess($destination, $action)) { return }
$check = Get-NTPodsBootVolume -Serial $BootloaderSerial
if ($null -eq $check -or $check.UniqueId -ne $target.UniqueId -or $check.DiskNumber -ne $target.DiskNumber -or
    $check.Root -ne $target.Root) { throw 'Bootloader identity changed before copy.' }
if ((Get-FileHash -LiteralPath $imageFile.FullName -Algorithm SHA256).Hash -ne $ExpectedSha256) {
    throw 'Recovery image changed before copy.'
}
Copy-Item -LiteralPath $imageFile.FullName -Destination $destination -ErrorAction Stop
Write-Output "Copied verified image to device $BootloaderSerial."
