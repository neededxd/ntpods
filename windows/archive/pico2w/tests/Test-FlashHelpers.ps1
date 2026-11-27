# Run with: powershell -NoProfile -ExecutionPolicy Bypass -File .\tests\Test-FlashHelpers.ps1
# Pure fixture tests. No real board is enumerated or written by this script.
[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '..\scripts\Firmware-Common.ps1')
$fixtureDir = Join-Path $PSScriptRoot ('.flash-fixtures-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $fixtureDir | Out-Null
$fixturePath = Join-Path $fixtureDir 'fixture.uf2'
$manifestPath = Join-Path $fixtureDir 'manifest.json'
$passed = 0

function Assert-True([bool]$Condition, [string]$Description) {
    if (-not $Condition) { throw "FAILED: $Description" }
    $script:passed++
    Write-Host "PASS $Description"
}
function Assert-Throws([scriptblock]$Action, [string]$Pattern, [string]$Description) {
    $message = ''
    try { & $Action | Out-Null } catch { $message = $_.Exception.Message }
    Assert-True ($message -match $Pattern) "$Description (expected '$Pattern', got '$message')"
}
function Set-U32([byte[]]$Bytes, [int]$Offset, [uint32]$Value) {
    [BitConverter]::GetBytes($Value).CopyTo($Bytes, $Offset)
}
function New-Image([switch]$Workaround) {
    $shift = 0
    if ($Workaround) { $shift = 512 }
    $bytes = New-Object byte[] (1024 + $shift)
    for ($i = 0; $i -lt 2; $i++) {
        $offset = $shift + $i * 512
        Set-U32 $bytes $offset 0x0a324655
        Set-U32 $bytes ($offset + 4) ([Convert]::ToUInt32('9e5d5157', 16))
        Set-U32 $bytes ($offset + 8) 0x2000
        Set-U32 $bytes ($offset + 12) (0x10000000 + 256 * $i)
        Set-U32 $bytes ($offset + 16) 256
        Set-U32 $bytes ($offset + 20) $i
        Set-U32 $bytes ($offset + 24) 2
        Set-U32 $bytes ($offset + 28) ([Convert]::ToUInt32('e48bff59', 16))
        Set-U32 $bytes ($offset + 508) 0x0ab16f30
    }
    if ($Workaround) {
        Set-U32 $bytes 0 0x0a324655
        Set-U32 $bytes 4 ([Convert]::ToUInt32('9e5d5157', 16))
        Set-U32 $bytes 8 0xa000
        Set-U32 $bytes 12 0x10ffff00
        Set-U32 $bytes 16 256
        Set-U32 $bytes 20 0
        Set-U32 $bytes 24 2
        Set-U32 $bytes 28 ([Convert]::ToUInt32('e48bff57', 16))
        for ($j = 0; $j -lt 256; $j++) { $bytes[32 + $j] = 0xef }
        Set-U32 $bytes 288 ([Convert]::ToUInt32('9957e304', 16))
        Set-U32 $bytes 508 0x0ab16f30
    }
    return ,$bytes
}
function Write-Fixture([byte[]]$Bytes) {
    [IO.File]::WriteAllBytes($fixturePath, $Bytes)
    return (Get-FileHash -LiteralPath $fixturePath -Algorithm SHA256).Hash
}
function Check-Fixture([byte[]]$Bytes) {
    $hash = Write-Fixture $Bytes
    Test-Uf2Image -Path $fixturePath -ExpectedSha256 $hash
}

try {
    $result = Check-Fixture (New-Image)
    Assert-True ($result.Verified -and $result.ImageBlocks -eq 2 -and $result.E10WorkaroundBlocks -eq 0) 'Valid RP2350 image passes'
    $result = Check-Fixture (New-Image -Workaround)
    Assert-True ($result.Verified -and $result.Blocks -eq 3 -and $result.ImageBlocks -eq 2 -and $result.E10WorkaroundBlocks -eq 1) 'E10 prefix is handled separately from image block numbering'
    Assert-Throws { Test-Uf2Image -Path $fixturePath -ExpectedSha256 ('0' * 64) } 'SHA-256 mismatch' 'Incorrect hash is rejected'

    $bytes = New-Image
    Assert-Throws { Check-Fixture $bytes[0..600] } 'Invalid UF2 length' 'Truncated block rejected'
    $bytes = New-Image
    $bytes[512] = 0
    Assert-Throws { Check-Fixture $bytes } 'magic' 'Corrupt second block header rejected'
    $bytes = New-Image
    Set-U32 $bytes 28 ([Convert]::ToUInt32('e48bff56', 16))
    Assert-Throws { Check-Fixture $bytes } 'family' 'RP2040 firmware rejected'
    $bytes = New-Image
    Set-U32 $bytes 8 0
    Assert-Throws { Check-Fixture $bytes } 'family or flags' 'Missing family identifier rejected'
    $bytes = New-Image
    Set-U32 $bytes 16 476
    Assert-Throws { Check-Fixture $bytes } 'payload or alignment' 'Unexpected RP2350 payload rejected'
    $bytes = New-Image
    Set-U32 $bytes 532 0
    Assert-Throws { Check-Fixture $bytes } 'Duplicate' 'Duplicate block number rejected'
    $bytes = New-Image
    Set-U32 $bytes 536 1
    Assert-Throws { Check-Fixture $bytes } 'numbering|inconsistent' 'Inconsistent block count rejected'
    $bytes = New-Image
    Set-U32 $bytes 524 0x10400000
    Assert-Throws { Check-Fixture $bytes } 'outside' 'Writes beyond Pico 2 W flash rejected'
    $bytes = New-Image
    Set-U32 $bytes 524 0x10000000
    Assert-Throws { Check-Fixture $bytes } 'overlapping' 'Overlapping flash pages rejected'
    $bytes = New-Image -Workaround
    $bytes[32] = 0
    Assert-Throws { Check-Fixture $bytes } 'workaround payload' 'Malformed E10 prefix rejected'
    $bytes = New-Image -Workaround
    Set-U32 $bytes 288 0
    Assert-Throws { Check-Fixture $bytes } 'absolute-family' 'Unrecognized absolute write rejected'

    $hash = Write-Fixture (New-Image)
    $manifest = @{ schemaVersion = 1; board = 'pico2_w'; firmware = @{ file = 'fixture.uf2'; sha256 = $hash } }
    $manifest | ConvertTo-Json | Set-Content -LiteralPath $manifestPath -Encoding UTF8
    $artifact = Get-FirmwareArtifact -ManifestPath $manifestPath
    Assert-True ($artifact.Path -eq $fixturePath) 'Manifest resolves only its adjacent firmware file'
    $scriptResult = & (Join-Path $PSScriptRoot '..\scripts\Test-Firmware.ps1') -ManifestPath $manifestPath
    Assert-True ($scriptResult.Verified -and $scriptResult.ImageBlocks -eq 2) 'Public verification script accepts a valid manifest'
    $scriptResult = & (Join-Path $PSScriptRoot '..\scripts\Test-Firmware.ps1') -Path $fixturePath -ExpectedSha256 $hash
    Assert-True ($scriptResult.Verified) 'Public verification script supports explicit file and hash'
    $scriptResult = & (Join-Path $PSScriptRoot '..\scripts\Flash-Pico.ps1') -ManifestPath $manifestPath -VerifyOnly
    Assert-True ($scriptResult.Verified) 'Flashing helper VerifyOnly validates without enumerating or writing a board'
    $manifest.firmware.file = '..\fixture.uf2'
    $manifest | ConvertTo-Json | Set-Content -LiteralPath $manifestPath -Encoding UTF8
    Assert-Throws { Get-FirmwareArtifact -ManifestPath $manifestPath } 'simple .uf2 filename' 'Manifest path traversal rejected'
    $manifest.firmware.file = 'fixture.uf2:stream'
    $manifest | ConvertTo-Json | Set-Content -LiteralPath $manifestPath -Encoding UTF8
    Assert-Throws { Get-FirmwareArtifact -ManifestPath $manifestPath } 'simple .uf2 filename' 'Manifest alternate data stream rejected'
    $manifest.firmware.file = 'fixture.uf2'
    $manifest.board = 'pico_w'
    $manifest | ConvertTo-Json | Set-Content -LiteralPath $manifestPath -Encoding UTF8
    Assert-Throws { Get-FirmwareArtifact -ManifestPath $manifestPath } 'Unsupported manifest' 'Wrong board manifest rejected'

    $bootInfo = "UF2 Bootloader v1.0`r`nModel: Raspberry Pi RP2350`r`nBoard-ID: RP2350`r`n"
    Assert-True (Test-PicoBootInfo -Text $bootInfo) 'RP2350 BOOTSEL identity accepted'
    Assert-True (-not (Test-PicoBootInfo -Text 'Board-ID: RP2350')) 'Ordinary text marker rejected'
    Assert-True (-not (Test-PicoBootInfo -Text $bootInfo.Replace('RP2350', 'RPI-RP2'))) 'RP2040 BOOTSEL identity rejected'
    $first = [pscustomobject]@{ Root = 'E:\'; BoardId = 'RP2350'; VolumeLabel = 'RP2350' }
    $second = [pscustomobject]@{ Root = 'F:\'; BoardId = 'RP2350'; VolumeLabel = 'RP2350' }
    Assert-True ((Select-PicoBootDrive -Candidates @($first)).Root -eq 'E:\') 'Single matching board selected'
    Assert-True ((Select-PicoBootDrive -Candidates @($first, $second) -Drive 'f:').Root -eq 'F:\') 'Explicit root selects intended board'
    Assert-Throws { Select-PicoBootDrive -Candidates @() } 'No Pico' 'Absent board rejected'
    Assert-Throws { Select-PicoBootDrive -Candidates @($first, $second) } 'Multiple' 'Ambiguous board selection rejected'
    Assert-Throws { Select-PicoBootDrive -Candidates @($first) -Drive 'E:\folder' } 'drive root' 'Subdirectory target rejected'
    Assert-Throws { Select-PicoBootDrive -Candidates @($first) -Drive '\\server\share' } 'drive root' 'Network target rejected'
    Assert-Throws { Select-PicoBootDrive -Candidates @($first) -Drive 'C:\' } 'not a detected' 'Unrecognized drive rejected'
    $fake = [pscustomobject]@{ Root = 'K:\workspace\'; BoardId = 'RP2350' }
    Assert-Throws { Select-PicoBootDrive -Candidates @($fake) } 'No Pico' 'Folder disguised as a candidate rejected'
    Write-Host "$passed flash-helper checks passed. No board was accessed." -ForegroundColor Green
} finally {
    # Only known fixture files are removed; never recursively delete a computed path.
    if (Test-Path -LiteralPath $fixturePath) { Remove-Item -LiteralPath $fixturePath -Force }
    if (Test-Path -LiteralPath $manifestPath) { Remove-Item -LiteralPath $manifestPath -Force }
    Remove-Item -LiteralPath $fixtureDir -ErrorAction SilentlyContinue
}
