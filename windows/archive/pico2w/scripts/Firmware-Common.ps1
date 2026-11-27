# Shared verification helpers. Compatible with Windows PowerShell 5.1.
# UF2 format: https://github.com/microsoft/uf2
# RP2350-E10 block: raspberrypi/picotool 2.1.1, elf2uf2/elf2uf2.cpp

function Get-FirmwareArtifact {
    [CmdletBinding()]
    param([Parameter(Mandatory = $true)][string]$ManifestPath)

    $manifestFile = Get-Item -LiteralPath $ManifestPath -ErrorAction Stop
    if ($manifestFile.PSIsContainer) { throw 'The firmware manifest must be a JSON file.' }
    $manifest = Get-Content -LiteralPath $manifestFile.FullName -Raw -ErrorAction Stop | ConvertFrom-Json -ErrorAction Stop
    if ($manifest.schemaVersion -ne 1 -or $manifest.board -cne 'pico2_w') {
        throw 'Unsupported manifest. Expected schemaVersion 1 and board pico2_w.'
    }
    $file = [string]$manifest.firmware.file
    # Only a simple UF2 basename may be resolved beside the manifest. Never
    # follow an absolute path, traversal, alternate data stream or subdirectory.
    if ($file -cnotmatch '^[A-Za-z0-9][A-Za-z0-9._-]*\.uf2$') {
        throw 'Manifest firmware.file must be a simple .uf2 filename, without directories.'
    }
    $sha = [string]$manifest.firmware.sha256
    if ($sha -notmatch '^[0-9a-fA-F]{64}$') { throw 'Manifest must contain a 64-character SHA-256 hash.' }
    [pscustomobject]@{
        Path = Join-Path $manifestFile.DirectoryName $file
        File = $file
        Sha256 = $sha.ToLowerInvariant()
        Board = 'pico2_w'
        ManifestPath = $manifestFile.FullName
    }
}

function Test-Uf2Image {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory = $true)][string]$Path,
        [Parameter(Mandatory = $true)][ValidatePattern('^[0-9a-fA-F]{64}$')][string]$ExpectedSha256
    )

    $file = Get-Item -LiteralPath $Path -ErrorAction Stop
    if ($file.PSIsContainer -or $file.Extension -ine '.uf2') { throw 'Firmware must be a .uf2 file.' }
    if ($file.Length -eq 0 -or $file.Length % 512 -ne 0 -or $file.Length -gt 8MB + 512) {
        throw 'Invalid UF2 length: expected complete 512-byte blocks for a 4 MB Pico 2 W.'
    }
    $bytes = [IO.File]::ReadAllBytes($file.FullName)
    $hashAlgorithm = [Security.Cryptography.SHA256]::Create()
    try { $sha = ([BitConverter]::ToString($hashAlgorithm.ComputeHash($bytes))).Replace('-', '').ToLowerInvariant() }
    finally { $hashAlgorithm.Dispose() }
    if ($sha -cne $ExpectedSha256.ToLowerInvariant()) {
        throw "Firmware SHA-256 mismatch. Expected $ExpectedSha256; got $sha. Nothing was flashed."
    }

    $armFamily = [Convert]::ToUInt32('e48bff59', 16)
    $absoluteFamily = [Convert]::ToUInt32('e48bff57', 16)
    $ignoreTag = [Convert]::ToUInt32('9957e304', 16)
    $magic1 = [Convert]::ToUInt32('9e5d5157', 16)
    $indices = New-Object 'System.Collections.Generic.HashSet[uint32]'
    $addresses = New-Object 'System.Collections.Generic.HashSet[uint32]'
    $declaredCount = 0
    $workaroundCount = 0
    $minAddress = [uint32]::MaxValue
    $maxAddress = [uint32]0
    $total = [int]($bytes.Length / 512)
    for ($i = 0; $i -lt $total; $i++) {
        $offset = $i * 512
        if ([BitConverter]::ToUInt32($bytes, $offset) -ne 0x0a324655 -or
            [BitConverter]::ToUInt32($bytes, $offset + 4) -ne $magic1 -or
            [BitConverter]::ToUInt32($bytes, $offset + 508) -ne 0x0ab16f30) {
            throw "Invalid UF2 magic in block $i."
        }
        $flags = [BitConverter]::ToUInt32($bytes, $offset + 8)
        $address = [BitConverter]::ToUInt32($bytes, $offset + 12)
        $payloadSize = [BitConverter]::ToUInt32($bytes, $offset + 16)
        $index = [BitConverter]::ToUInt32($bytes, $offset + 20)
        $count = [BitConverter]::ToUInt32($bytes, $offset + 24)
        $family = [BitConverter]::ToUInt32($bytes, $offset + 28)
        if ($payloadSize -ne 256 -or $address % 256 -ne 0) {
            throw "Invalid RP2350 UF2 payload or alignment in block $i."
        }

        if ($family -eq $absoluteFamily) {
            # picotool prefixes RP2350 files with an E10 workaround block. It
            # has its own numBlocks=2, so it must not be counted as image data.
            # Older silicon may erase its target sector; newer silicon ignores
            # this tagged block. Accept only this narrowly recognized pattern.
            if ($i -ne 0 -or $flags -ne 0xa000 -or $index -ne 0 -or $count -ne 2 -or
                $address -notin @(0x103fff00, 0x10ffff00) -or [BitConverter]::ToUInt32($bytes, $offset + 288) -ne $ignoreTag) {
                throw 'Unsupported absolute-family UF2 block; expected the Pico 2 W E10 workaround.'
            }
            for ($j = 0; $j -lt 256; $j++) {
                if ($bytes[$offset + 32 + $j] -ne 0xef) { throw 'Malformed RP2350-E10 workaround payload.' }
            }
            $workaroundCount++
            continue
        }

        if ($family -ne $armFamily -or $flags -ne 0x2000) {
            throw "Unsupported UF2 family or flags in block $i. Expected an RP2350 Arm image."
        }
        if ($count -eq 0 -or $count -gt $total -or $index -ge $count) { throw "Invalid UF2 block numbering in block $i." }
        if ($declaredCount -eq 0) { $declaredCount = $count }
        if ($count -ne $declaredCount) { throw 'UF2 image has inconsistent block counts.' }
        if (-not $indices.Add($index)) { throw "Duplicate UF2 image block number $index." }
        if ($address -lt 0x10000000 -or ([uint64]$address + $payloadSize) -gt 0x10400000) {
            throw "UF2 block $i writes outside the Pico 2 W's 4 MB flash."
        }
        if (-not $addresses.Add($address)) { throw "UF2 image has overlapping flash pages at $address." }
        if ($address -lt $minAddress) { $minAddress = $address }
        if ($address + $payloadSize -gt $maxAddress) { $maxAddress = $address + $payloadSize }
    }
    if ($indices.Count -eq 0 -or $indices.Count -ne $declaredCount -or
        $total -ne $declaredCount + $workaroundCount -or $minAddress -ne 0x10000000) {
        throw 'UF2 image is incomplete or does not start at the Pico 2 W flash base.'
    }
    [pscustomobject]@{
        Path = $file.FullName
        Sha256 = $sha
        Board = 'pico2_w'
        Family = 'RP2350_ARM_S'
        Bytes = $bytes.Length
        Blocks = $total
        ImageBlocks = $indices.Count
        E10WorkaroundBlocks = $workaroundCount
        FlashStart = ('0x{0:x8}' -f $minAddress)
        FlashEndExclusive = ('0x{0:x8}' -f $maxAddress)
        Verified = $true
    }
}

function Test-PicoBootInfo {
    [CmdletBinding()]
    param([AllowEmptyString()][string]$Text)
    # BOOTSEL identifies the chip, not the radio/board model. RP2350 alone
    # cannot distinguish Pico 2 W from other RP2350 boards.
    return [bool]($Text -match '(?m)^UF2 Bootloader\b' -and $Text -match '(?m)^Board-ID:\s*RP2350\s*$')
}

function Get-PicoBootDrives {
    [CmdletBinding()]
    param()
    foreach ($driveInfo in [IO.DriveInfo]::GetDrives()) {
        try {
            if ($driveInfo.DriveType -ne [IO.DriveType]::Removable -or -not $driveInfo.IsReady) { continue }
            $root = $driveInfo.RootDirectory.FullName
            $infoFile = Join-Path $root 'INFO_UF2.TXT'
            if (-not (Test-Path -LiteralPath $infoFile -PathType Leaf)) { continue }
            $info = Get-Content -LiteralPath $infoFile -Raw -ErrorAction Stop
            if (Test-PicoBootInfo -Text $info) {
                [pscustomobject]@{ Root = $root; BoardId = 'RP2350'; VolumeLabel = $driveInfo.VolumeLabel }
            }
        } catch { Write-Verbose "Could not inspect drive $($driveInfo.Name): $_" }
    }
}

function Select-PicoBootDrive {
    [CmdletBinding()]
    param(
        [AllowEmptyCollection()][object[]]$Candidates,
        [string]$Drive
    )
    $valid = @($Candidates | Where-Object { $_.Root -match '^[A-Za-z]:\\$' -and $_.BoardId -ceq 'RP2350' })
    if ($Drive) {
        if ($Drive -notmatch '^[A-Za-z]:[\\/]?$') {
            throw 'Drive must be a drive root such as E:\, never a folder or network path.'
        }
        $root = $Drive.Substring(0, 1).ToUpperInvariant() + ':\'
        $matches = @($valid | Where-Object { $_.Root -ieq $root })
        if ($matches.Count -ne 1) { throw "$root is not a detected removable RP2350 BOOTSEL drive. Nothing was flashed." }
        return $matches[0]
    }
    if ($valid.Count -eq 0) {
        throw 'No Pico 2 W BOOTSEL drive found. Hold BOOTSEL while connecting its USB data cable, release it when the RP2350 drive appears, then run FLASH-PICO.cmd again.'
    }
    if ($valid.Count -ne 1) { throw 'Multiple RP2350 BOOTSEL drives found. Disconnect the other boards, or pass -Drive E:\ for the intended Pico 2 W.' }
    return $valid[0]
}
