# SPDX-License-Identifier: MIT
Set-StrictMode -Version 2.0

function Test-NTPodsBridgeImage {
    [CmdletBinding()]
    param([Parameter(Mandatory=$true)][string]$Path, [string]$ManifestPath)
    $image = Get-Item -LiteralPath $Path -ErrorAction Stop
    if ($image.PSIsContainer) { throw 'Expected a UF2 file.' }
    if ($image.Length -gt 4194304) { throw 'UF2 is larger than the maximum image for 2 MB flash.' }
    $bytes = [IO.File]::ReadAllBytes($image.FullName)
    if ($bytes.Length -eq 0 -or ($bytes.Length % 512) -ne 0) { throw 'Invalid UF2 length; expected complete 512-byte blocks.' }
    $count = [uint32]($bytes.Length / 512)
    $previousEnd = [uint64]0
    $firstAddress = [uint64]0
    for ($index = 0; $index -lt $count; $index++) {
        $offset = [int]($index * 512)
        if ([BitConverter]::ToUInt32($bytes,$offset) -ne [uint32]0x0A324655 -or
            [BitConverter]::ToUInt32($bytes,$offset+4) -ne [Convert]::ToUInt32('9E5D5157',16) -or
            [BitConverter]::ToUInt32($bytes,$offset+508) -ne [uint32]0x0AB16F30) { throw "Invalid UF2 magic at block $index." }
        $flags = [BitConverter]::ToUInt32($bytes,$offset+8)
        $address = [uint64][BitConverter]::ToUInt32($bytes,$offset+12)
        $length = [BitConverter]::ToUInt32($bytes,$offset+16)
        $number = [BitConverter]::ToUInt32($bytes,$offset+20)
        $total = [BitConverter]::ToUInt32($bytes,$offset+24)
        $family = [BitConverter]::ToUInt32($bytes,$offset+28)
        if ($flags -ne 0x2000 -or $family -ne [Convert]::ToUInt32('E48BFF56',16)) { throw "UF2 block $index is not ordinary RP2040 flash firmware." }
        if ($length -ne 256 -or ($address % 256) -ne 0) { throw "UF2 block $index has invalid payload size or alignment." }
        if ($number -ne $index -or $total -ne $count) { throw "UF2 block numbering/count is invalid at block $index." }
        if ($address -lt [uint64]0x10000000 -or ($address+256) -gt [uint64]0x10200000) { throw "UF2 block $index is outside the dongle's 2 MB flash." }
        if ($index -eq 0) {
            $firstAddress = $address
            if ($address -ne [uint64]0x10000000) { throw 'UF2 does not start at the RP2040 flash boot address.' }
        } elseif ($address -lt $previousEnd) { throw "UF2 block $index overlaps an earlier block or is out of order." }
        $previousEnd = $address+256
    }
    $hash = (Get-FileHash -LiteralPath $image.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
    $manifestVerified = $false
    if ($ManifestPath -and (Test-Path -LiteralPath $ManifestPath)) {
        $manifest = Get-Content -LiteralPath $ManifestPath -Raw | ConvertFrom-Json -ErrorAction Stop
        $record = $null
        if ($null -ne $manifest.PSObject.Properties['firmware']) { $record = $manifest.firmware }
        elseif ($null -ne $manifest.PSObject.Properties['bridge']) { $record = $manifest.bridge }
        elseif ($null -ne $manifest.PSObject.Properties['image'] -and $null -ne $manifest.PSObject.Properties['sha256']) {
            $record = [PSCustomObject]@{ file = $manifest.image; sha256 = $manifest.sha256 }
        }
        if ($null -eq $record -or $null -eq $record.PSObject.Properties['file'] -or
            $null -eq $record.PSObject.Properties['sha256']) { throw 'Firmware manifest does not contain file and SHA256 fields.' }
        if ($record.file -isnot [string] -or [IO.Path]::GetFileName($record.file) -cne $record.file -or
            $record.file -cne $image.Name) { throw 'Firmware manifest names a different or unsafe file path.' }
        if ($record.sha256 -isnot [string] -or $record.sha256 -notmatch '^[0-9a-fA-F]{64}$' -or
            $record.sha256 -ne $hash) { throw 'Firmware SHA256 does not match its manifest.' }
        $manifestVerified = $true
    }
    [PSCustomObject]@{
        Path = $image.FullName; File = $image.Name; Sha256 = $hash
        Blocks = $count; Bytes = $bytes.Length; FirstAddress = $firstAddress
        FlashEnd = $previousEnd; ManifestVerified = $manifestVerified
    }
}

function Get-NTPodsBootVolume {
    [CmdletBinding()]
    param([Parameter(Mandatory=$true)][string]$Serial)
    $disks = @(Get-Disk -ErrorAction Stop | Where-Object {
        $_.BusType -eq 'USB' -and ([string]$_.SerialNumber).Trim() -eq $Serial
    })
    if ($disks.Count -eq 0) { return $null }
    if ($disks.Count -ne 1) { throw 'Multiple USB disks have the expected bootloader serial; refusing an ambiguous target.' }
    $disk = $disks[0]
    if ($disk.IsBoot -or $disk.IsSystem) { throw 'Refusing to write firmware to a system disk.' }
    $volumes = @()
    foreach ($partition in @(Get-Partition -DiskNumber $disk.Number -ErrorAction Stop)) {
        if (-not $partition.DriveLetter) { continue }
        $volume = Get-Volume -DriveLetter $partition.DriveLetter -ErrorAction Stop
        if ($volume.DriveType -eq 'Removable' -and $volume.FileSystemLabel -eq 'RPI-RP2') {
            $root = '{0}:\' -f $volume.DriveLetter
            $infoPath = [IO.Path]::Combine($root,'INFO_UF2.TXT')
            if (-not (Test-Path -LiteralPath $infoPath -PathType Leaf)) { throw 'The expected bootloader disk has no INFO_UF2.TXT.' }
            $info = Get-Content -LiteralPath $infoPath -Raw -ErrorAction Stop
            if ($info -notmatch '(?m)^Board-ID:\s*RPI-RP2\s*$' -or
                $info -notmatch '(?m)^Model:\s*(Raspberry Pi RP2|.*RP2040.*)\s*$') {
                throw 'INFO_UF2.TXT does not identify an RP2040 bootloader.'
            }
            $volumes += [PSCustomObject]@{
                Root = $root; DiskNumber = $disk.Number; Serial = ([string]$disk.SerialNumber).Trim()
                UniqueId = [string]$volume.UniqueId; DriveLetter = [string]$volume.DriveLetter
            }
        }
    }
    # Windows exposes the USB disk before assigning/mounting its volume after
    # BOOTSEL. An incomplete enumeration is retryable; no write is permitted.
    if ($volumes.Count -eq 0) { return $null }
    if ($volumes.Count -ne 1) { throw 'The selected USB disk has multiple removable RPI-RP2 bootloader volumes.' }
    return $volumes[0]
}

function Get-NTPodsPcmPort {
    [CmdletBinding()]
    param([Parameter(Mandatory=$true)][string]$Serial)
    $expectedParent = 'USB\VID_CAFE&PID_4012\' + $Serial
    $found = @()
    foreach ($device in @(Get-CimInstance Win32_SerialPort -ErrorAction Stop)) {
        if ($device.PNPDeviceID -notmatch '^USB\\VID_CAFE&PID_4012&MI_02\\' -or
            $device.DeviceID -notmatch '^COM[1-9][0-9]*$') { continue }
        $parent = Get-PnpDeviceProperty -InstanceId $device.PNPDeviceID -KeyName 'DEVPKEY_Device_Parent' -ErrorAction Stop
        if ([string]$parent.Data -eq $expectedParent) { $found += [string]$device.DeviceID }
    }
    if ($found.Count -gt 1) { throw 'Multiple PCM interfaces match the expected dongle serial.' }
    if ($found.Count -eq 1) { return $found[0] }
    return $null
}
