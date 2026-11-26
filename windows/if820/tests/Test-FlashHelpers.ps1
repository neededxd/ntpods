[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0
. (Join-Path $PSScriptRoot '..\scripts\Firmware-FlashHelpers.ps1')
$script:checks = 0
function Assert-Test([bool]$Pass,[string]$Name) {
    if (-not $Pass) { throw "Flash helper test failed: $Name" }
    $script:checks++
}
function Assert-Rejected([scriptblock]$Action,[string]$Name) {
    $rejected=$false
    try { & $Action | Out-Null } catch { $rejected=$true }
    Assert-Test $rejected $Name
}
$directory = Join-Path ([IO.Path]::GetTempPath()) ('ntpods-flash-test-' + [Guid]::NewGuid().ToString('N'))
[void][IO.Directory]::CreateDirectory($directory)
$path = Join-Path $directory 'bridge.uf2'
$manifestPath = Join-Path $directory 'manifest.json'
$good = New-Object byte[] 1024
function Put-U32([byte[]]$Bytes,[int]$Offset,[uint32]$Value) { [BitConverter]::GetBytes($Value).CopyTo($Bytes,$Offset) }
foreach ($index in 0..1) {
    $offset=$index*512
    Put-U32 $good $offset 0x0A324655
    Put-U32 $good ($offset+4) ([Convert]::ToUInt32('9E5D5157',16))
    Put-U32 $good ($offset+8) 0x2000
    Put-U32 $good ($offset+12) (0x10000000+$index*256)
    Put-U32 $good ($offset+16) 256
    Put-U32 $good ($offset+20) $index
    Put-U32 $good ($offset+24) 2
    Put-U32 $good ($offset+28) ([Convert]::ToUInt32('E48BFF56',16))
    Put-U32 $good ($offset+508) 0x0AB16F30
}
try {
    [IO.File]::WriteAllBytes($path,$good)
    $result=Test-NTPodsBridgeImage $path
    Assert-Test ($result.Blocks -eq 2 -and $result.FlashEnd -eq 0x10000200) 'valid image'
    $mutations=@(
        @(0,0),@(4,0),@(508,0),@(8,0),@(8,0x2001),@(12,0x20000000),@(12,0x10000100),
        @(16,128),@(20,1),@(24,3),@(28,0),@(524,0x10000000),@(524,0x101FFF80),
        @(524,0x10200000),@(532,0),@(536,1)
    )
    foreach ($mutation in $mutations) {
        $bad=[byte[]]$good.Clone()
        Put-U32 $bad $mutation[0] $mutation[1]
        [IO.File]::WriteAllBytes($path,$bad)
        Assert-Rejected { Test-NTPodsBridgeImage $path } ('UF2 corruption at ' + $mutation[0])
    }
    [IO.File]::WriteAllBytes($path,(New-Object byte[] 0))
    Assert-Rejected { Test-NTPodsBridgeImage $path } 'empty image'
    [IO.File]::WriteAllBytes($path,(New-Object byte[] 513))
    Assert-Rejected { Test-NTPodsBridgeImage $path } 'truncated image'
    [IO.File]::WriteAllBytes($path,$good)
    $hash=(Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash
    $manifest=[ordered]@{firmware=@{file='bridge.uf2';sha256=$hash}}
    [IO.File]::WriteAllText($manifestPath,($manifest|ConvertTo-Json -Depth 3))
    Assert-Test (Test-NTPodsBridgeImage $path $manifestPath).ManifestVerified 'matching manifest'
    $manifest.firmware.sha256='0'*64
    [IO.File]::WriteAllText($manifestPath,($manifest|ConvertTo-Json -Depth 3))
    Assert-Rejected { Test-NTPodsBridgeImage $path $manifestPath } 'wrong SHA256'
    $manifest.firmware.sha256=$hash
    $manifest.firmware.file='..\bridge.uf2'
    [IO.File]::WriteAllText($manifestPath,($manifest|ConvertTo-Json -Depth 3))
    Assert-Rejected { Test-NTPodsBridgeImage $path $manifestPath } 'path traversal in manifest'
    [IO.File]::WriteAllText($manifestPath,('{"image":"bridge.uf2","sha256":"'+$hash+'"}'))
    Assert-Test (Test-NTPodsBridgeImage $path $manifestPath).ManifestVerified 'backup manifest schema'

    # Mock disk discovery. Neither these functions nor the test perform writes
    # to a real drive; Get-NTPodsBootVolume's identity gates remain production code.
    $script:fakeDisks=@([PSCustomObject]@{Number=42;BusType='USB';SerialNumber='112233445566';IsBoot=$false;IsSystem=$false})
    $script:fakeVolume=[PSCustomObject]@{DriveType='Removable';FileSystemLabel='RPI-RP2';DriveLetter='Z';UniqueId='test-volume'}
    $script:fakeInfo="UF2 Bootloader v2.0`nModel: Raspberry Pi RP2`nBoard-ID: RPI-RP2`n"
    function Get-Disk { [CmdletBinding()]param() $script:fakeDisks }
    function Get-Partition { [CmdletBinding()]param([int]$DiskNumber) [PSCustomObject]@{DriveLetter='Z'} }
    function Get-Volume { [CmdletBinding()]param([string]$DriveLetter) $script:fakeVolume }
    function Test-Path { [CmdletBinding()]param([string]$LiteralPath,[string]$PathType) return $LiteralPath -eq 'Z:\INFO_UF2.TXT' }
    function Get-Content { [CmdletBinding()]param([string]$LiteralPath,[switch]$Raw) $script:fakeInfo }
    $target=Get-NTPodsBootVolume '112233445566'
    Assert-Test ($target.DiskNumber -eq 42 -and $target.Root -eq 'Z:\') 'exact removable bootloader'
    Assert-Test ($null -eq (Get-NTPodsBootVolume 'wrong-serial')) 'ignore unrelated USB disk'
    $script:fakeDisks[0].IsSystem=$true
    Assert-Rejected { Get-NTPodsBootVolume '112233445566' } 'refuse system disk'
    $script:fakeDisks[0].IsSystem=$false
    $script:fakeVolume.DriveType='Fixed'
    Assert-Test ($null -eq (Get-NTPodsBootVolume '112233445566')) 'ignore fixed disk'
    $script:fakeVolume.DriveType='Removable';$script:fakeVolume.FileSystemLabel='DATA'
    Assert-Test ($null -eq (Get-NTPodsBootVolume '112233445566')) 'wait for correct volume label'
    $script:fakeVolume.FileSystemLabel='RPI-RP2';$script:fakeInfo='Board-ID: RP2350'
    Assert-Rejected { Get-NTPodsBootVolume '112233445566' } 'refuse wrong ROM family'
    $script:fakeDisks += $script:fakeDisks[0]
    Assert-Rejected { Get-NTPodsBootVolume '112233445566' } 'refuse duplicate serial'
    Write-Output "IF820 flash helper tests passed ($script:checks checks; no device changes or real volume writes)."
} finally {
    foreach ($file in @($path,$manifestPath)) { if ([IO.File]::Exists($file)) { [IO.File]::Delete($file) } }
    [IO.Directory]::Delete($directory)
}
