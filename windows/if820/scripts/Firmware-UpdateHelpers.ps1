# SPDX-License-Identifier: MIT
Set-StrictMode -Version 2.0
. (Join-Path $PSScriptRoot 'Firmware-FlashHelpers.ps1')

function Get-NTPodsFirmwareBundle {
    [CmdletBinding()]
    param([Parameter(Mandatory=$true)][string]$BundleRoot)
    $manifestPath = Join-Path $BundleRoot 'firmware.json'
    $imagePath = Join-Path $BundleRoot 'bridge.uf2'
    $manifest = Get-Content -LiteralPath $manifestPath -Raw -ErrorAction Stop | ConvertFrom-Json -ErrorAction Stop
    if ($manifest.schemaVersion -ne 1 -or $manifest.board -cne 'ezurio-450-00185-rp2040-cyw20820' -or
        $manifest.version -notmatch '^\d+\.\d+\.\d+(?:[-+][0-9A-Za-z.-]+)?$' -or
        $manifest.firmware.file -cne 'bridge.uf2' -or $manifest.firmware.family -cne 'RP2040' -or
        $manifest.firmware.usbVid -ne 'CAFE' -or $manifest.firmware.usbPid -ne '4012') {
        throw 'The bundled firmware manifest is not for the Ezurio 450-00185 IF820 dongle.'
    }
    $image = Test-NTPodsBridgeImage -Path $imagePath -ManifestPath $manifestPath
    if (-not $image.ManifestVerified -or $manifest.firmware.bytes -ne $image.Bytes) {
        throw 'The bundled firmware does not match its manifest size and checksum.'
    }
    [PSCustomObject]@{ version=$manifest.version; sha256=$image.Sha256; board=$manifest.board; bytes=$image.Bytes; image=$image }
}

function Test-NTPodsFirmwareLocation {
    param([object[]]$First,[object[]]$Second)
    foreach ($left in @($First)) {
        if ($left -isnot [string] -or -not $left -or $left.Length -gt 1024) { continue }
        foreach ($right in @($Second)) {
            if ($right -is [string] -and [string]::Equals($left,$right,[StringComparison]::OrdinalIgnoreCase)) { return $true }
        }
    }
    return $false
}

function Assert-NTPodsFirmwareTarget {
    param([Parameter(Mandatory=$true)]$Target)
    if ($Target.kind -notin @('ntpods','factory','prepared','bootloader') -or
        $Target.serial -isnot [string] -or $Target.serial -notmatch '^[0-9A-Fa-f]{1,64}$' -or
        $Target.instance_id -isnot [string]) { throw 'The selected dongle identity is invalid. Refresh the device list.' }
    $paths=@($Target.location_paths)
    if ($paths.Count -eq 0) { throw 'The selected dongle has no physical USB location. Reconnect it and refresh.' }
    foreach ($path in $paths) {
        if ($path -isnot [string] -or $path.Length -gt 1024 -or $path -notmatch '(?i)USB\([0-9]+\)') {
            throw 'The selected dongle has an invalid physical USB location.'
        }
    }
    if ($Target.kind -eq 'bootloader') {
        if ($Target.bootloader_serial -notmatch '^[0-9A-Fa-f]{1,64}$' -or
            $Target.instance_id -ne ('USB\VID_2E8A&PID_0003\'+$Target.bootloader_serial)) {
            throw 'The selected RP2040 bootloader identity is invalid.'
        }
    } else {
        $prefix=if($Target.kind -eq 'ntpods'){'USB\VID_CAFE&PID_4012\'}else{'USB\VID_3016&PID_0008\'}
        if ($Target.instance_id -ne ($prefix+$Target.serial)) { throw 'The selected dongle USB identity does not match its serial and model.' }
        if ($Target.kind -eq 'prepared' -and $Target.bootloader_serial -notmatch '^[0-9A-Fa-f]{1,64}$') {
            throw 'Prepared factory firmware requires the verified RP2040 bootloader serial.'
        }
    }
}

function Get-NTPodsFirmwareUsbDevices {
    [CmdletBinding()]
    param()
    foreach ($device in @(Get-PnpDevice -PresentOnly -ErrorAction Stop)) {
        if ($device.InstanceId -notmatch '^USB\\VID_(CAFE&PID_4012|3016&PID_0008|2E8A&PID_0003)\\([0-9A-Fa-f]{1,64})$') { continue }
        $id=$Matches[1];$serial=$Matches[2]
        $kind=switch($id){'CAFE&PID_4012'{'ntpods'}'3016&PID_0008'{'factory'}default{'bootloader'}}
        $paths=@()
        try { $paths=@((Get-PnpDeviceProperty -InstanceId $device.InstanceId -KeyName 'DEVPKEY_Device_LocationPaths' -ErrorAction Stop).Data | Where-Object { $_ -is [string] -and $_ -match '(?i)USB\([0-9]+\)' }) }
        catch { $paths=@() }
        $pcm=$null
        if($kind -eq 'ntpods') { $pcm=Get-NTPodsPcmPort -Serial $serial }
        [PSCustomObject]@{kind=$kind;serial=$serial;instance_id=[string]$device.InstanceId;location_paths=$paths;pcm_port=$pcm}
    }
}

function Get-NTPodsFirmwareIdentityPath {
    if (-not $env:LOCALAPPDATA) { throw 'The current user data folder is unavailable.' }
    return (Join-Path $env:LOCALAPPDATA 'NTPods\if820-firmware-devices.json')
}

function Get-NTPodsFirmwareIdentities {
    param()
    $path=Get-NTPodsFirmwareIdentityPath
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { return }
    # An invalid mapping never authorizes a generic bootloader. Normal-mode
    # updates can establish a fresh mapping through a controlled transition.
    try {
        $data=Get-Content -LiteralPath $path -Raw -ErrorAction Stop | ConvertFrom-Json -ErrorAction Stop
        if($data.schemaVersion -ne 1) { return }
        foreach($entry in @($data.devices)) {
            if($entry.serial -match '^[0-9A-Fa-f]{1,64}$' -and $entry.bootloader_serial -match '^[0-9A-Fa-f]{1,64}$') { $entry }
        }
    } catch { return }
}

function Save-NTPodsFirmwareIdentity {
    param([Parameter(Mandatory=$true)]$Target,[Parameter(Mandatory=$true)]$Bootloader)
    $path=Get-NTPodsFirmwareIdentityPath
    $directory=Split-Path -Parent $path
    [void][IO.Directory]::CreateDirectory($directory)
    $entries=@(Get-NTPodsFirmwareIdentities | Where-Object { $_.serial -ne $Target.serial -and $_.bootloader_serial -ne $Bootloader.serial })
    $entries+= [PSCustomObject]@{serial=$Target.serial;bootloader_serial=$Bootloader.serial;location_paths=@($Bootloader.location_paths);recorded_utc=[DateTime]::UtcNow.ToString('o')}
    $temporary=Join-Path $directory ('if820-firmware-devices.'+[Guid]::NewGuid().ToString('N')+'.tmp')
    try {
        [IO.File]::WriteAllText($temporary,([ordered]@{schemaVersion=1;devices=$entries}|ConvertTo-Json -Depth 5),[Text.UTF8Encoding]::new($false))
        Move-Item -LiteralPath $temporary -Destination $path -Force -ErrorAction Stop
    } finally { if([IO.File]::Exists($temporary)){[IO.File]::Delete($temporary)} }
}

function Get-NTPodsFirmwareTargets {
    [CmdletBinding()]
    param()
    $identities=@(Get-NTPodsFirmwareIdentities)
    foreach($device in @(Get-NTPodsFirmwareUsbDevices)) {
        $trusted=@($device.location_paths).Count -gt 0
        $serial=$device.serial;$bootSerial=$null
        $message=''
        if($device.kind -eq 'bootloader') {
            $bootSerial=$device.serial
            $known=@($identities | Where-Object {$_.bootloader_serial -eq $bootSerial})
            $trusted=$trusted -and $known.Count -eq 1
            if($trusted){$serial=$known[0].serial}else{$message='Unverified RP2040 bootloader. Restart this dongle in its normal firmware before setup; another Pico cannot be selected safely.'}
        } elseif($device.kind -eq 'ntpods' -and -not $device.pcm_port) {
            $trusted=$false;$message='Waiting for the NTPods PCM serial interface. Reconnect the dongle and refresh.'
        }
        if(-not $trusted -and -not $message){$message='Physical USB identity is unavailable. Reconnect the dongle and refresh.'}
        [PSCustomObject]@{kind=$device.kind;serial=$serial;instance_id=$device.instance_id;location_paths=@($device.location_paths);pcm_port=$device.pcm_port;bootloader_serial=$bootSerial;trusted=[bool]$trusted;message=$message}
    }
}

function Resolve-NTPodsFirmwareApplication {
    param([Parameter(Mandatory=$true)]$Target,[object[]]$Devices)
    Assert-NTPodsFirmwareTarget $Target
    $kind=if($Target.kind -eq 'prepared'){'factory'}else{$Target.kind}
    $matches=@($Devices | Where-Object { $_.kind -eq $kind -and $_.serial -eq $Target.serial -and $_.instance_id -eq $Target.instance_id -and (Test-NTPodsFirmwareLocation $_.location_paths $Target.location_paths) })
    if($matches.Count -gt 1){throw 'Multiple devices match the selected dongle identity; disconnect duplicates and refresh.'}
    if($matches.Count -eq 1){return $matches[0]}
    return $null
}

function Resolve-NTPodsFirmwareBootloader {
    param([Parameter(Mandatory=$true)]$Target,[object[]]$Devices)
    Assert-NTPodsFirmwareTarget $Target
    $expected=$null
    if($null -ne $Target.PSObject.Properties['bootloader_serial']){$expected=$Target.bootloader_serial}
    $matches=@($Devices | Where-Object { $_.kind -eq 'bootloader' -and (Test-NTPodsFirmwareLocation $_.location_paths $Target.location_paths) })
    if($matches.Count -gt 1){throw 'Multiple RP2040 bootloaders match the dongle physical location; no firmware was written.'}
    if($matches.Count -eq 0){return $null}
    if($expected -and $matches[0].serial -ne $expected){throw 'A different RP2040 bootloader appeared at the selected USB location. No firmware was written.'}
    return $matches[0]
}

function Get-NTPodsFirmwareClock { return [DateTime]::UtcNow }
function Wait-NTPodsFirmwarePoll { Start-Sleep -Milliseconds 350 }
function Enter-NTPodsFirmwareBootloader {
    param([Parameter(Mandatory=$true)][string]$PcmPort)
    if($PcmPort -notmatch '^COM[1-9][0-9]*$'){throw 'The dongle PCM port is invalid.'}
    $serial=New-Object IO.Ports.SerialPort($PcmPort,1200,'None',8,'One')
    try { $serial.DtrEnable=$true;$serial.Open();Start-Sleep -Milliseconds 250 }
    finally { $serial.Dispose() }
}

function Wait-NTPodsFirmwareBootloader {
    param([Parameter(Mandatory=$true)]$Target,[int]$TimeoutMilliseconds=20000)
    $deadline=(Get-NTPodsFirmwareClock).AddMilliseconds($TimeoutMilliseconds)
    do {
        $boot=Resolve-NTPodsFirmwareBootloader $Target @(Get-NTPodsFirmwareUsbDevices)
        if($null -ne $boot) {
            $volume=Get-NTPodsBootVolume -Serial $boot.serial
            if($null -ne $volume){return [PSCustomObject]@{device=$boot;volume=$volume}}
        }
        Wait-NTPodsFirmwarePoll
    } while((Get-NTPodsFirmwareClock) -lt $deadline)
    throw 'The selected dongle did not enter its RP2040 bootloader within 20 seconds. Reconnect it and retry. If normal firmware cannot start, hold its BOOTSEL pinhole while inserting it, then refresh.'
}

function Invoke-NTPodsFirmwareUpdate {
    [CmdletBinding()]
    param([Parameter(Mandatory=$true)]$Target,[Parameter(Mandatory=$true)][string]$BundleRoot,
        [Parameter(Mandatory=$true)][string]$ExpectedSha256,[Parameter(Mandatory=$true)][scriptblock]$Progress)
    Assert-NTPodsFirmwareTarget $Target
    $bundle=Get-NTPodsFirmwareBundle $BundleRoot
    if($ExpectedSha256 -notmatch '^[0-9a-fA-F]{64}$' -or $bundle.sha256 -ne $ExpectedSha256){throw 'The bundled firmware changed after review. Refresh and confirm the update again.'}
    if(@(Get-Process -Name 'NTPods-IF820' -ErrorAction SilentlyContinue).Count){throw 'The audio companion still owns the dongle. Stop audio in NTPods and close any standalone audio panel before retrying.'}
    $devices=@(Get-NTPodsFirmwareUsbDevices)
    if($Target.kind -eq 'ntpods') {
        $current=Resolve-NTPodsFirmwareApplication $Target $devices
        if($null -eq $current -or -not $current.pcm_port){throw 'The selected NTPods dongle changed or disconnected. Reconnect it and refresh before flashing.'}
        # Do not infer a target merely because a new removable disk appears.
        # Require a controlled transition with no pre-existing bootloader.
        if(@($devices | Where-Object {$_.kind -eq 'bootloader'}).Count){throw 'Disconnect other RP2040 devices in BOOTSEL mode before updating this dongle.'}
        & $Progress 'entering_bootloader' 'Restarting the selected dongle into its USB bootloader.'
        Enter-NTPodsFirmwareBootloader -PcmPort $current.pcm_port
    } elseif($Target.kind -eq 'bootloader') {
        $known=@(Get-NTPodsFirmwareIdentities | Where-Object {$_.serial -eq $Target.serial -and $_.bootloader_serial -eq $Target.bootloader_serial})
        if($known.Count -ne 1){throw 'This RP2040 bootloader has not been verified as your IF820. Restart it in normal firmware before setup.'}
    } elseif($Target.kind -ne 'prepared') {
        throw 'Factory IF820 radio setup must finish before its USB bridge can be replaced.'
    }
    & $Progress 'waiting_bootloader' 'Waiting for the same physical dongle to mount its bootloader disk.'
    $selected=Wait-NTPodsFirmwareBootloader $Target
    # A controlled transition is also the recovery identity for an interrupted
    # copy. Persist it before writing; never persist unknown cold BOOTSEL boards.
    Save-NTPodsFirmwareIdentity $Target $selected.device
    $image=Get-NTPodsFirmwareBundle $BundleRoot
    if($image.sha256 -ne $bundle.sha256){throw 'Firmware changed during target selection. No firmware was written.'}
    $again=Resolve-NTPodsFirmwareBootloader $Target @(Get-NTPodsFirmwareUsbDevices)
    if($null -eq $again -or $again.serial -ne $selected.device.serial){throw 'The physical bootloader identity changed before the write. No firmware was written.'}
    $volume=Get-NTPodsBootVolume -Serial $again.serial
    if($null -eq $volume -or $volume.Root -ne $selected.volume.Root -or $volume.DiskNumber -ne $selected.volume.DiskNumber -or $volume.UniqueId -ne $selected.volume.UniqueId){throw 'The bootloader disk changed before the write. No firmware was written.'}
    & $Progress 'writing' 'Writing the verified NTPods USB bridge. Keep the dongle connected.'
    Copy-Item -LiteralPath $image.image.Path -Destination ([IO.Path]::Combine($volume.Root,'bridge.uf2')) -ErrorAction Stop
    & $Progress 'verifying' 'Firmware copied. Waiting for the NTPods USB audio and serial interfaces.'
    $deadline=(Get-NTPodsFirmwareClock).AddSeconds(30)
    do {
        $matches=@(Get-NTPodsFirmwareUsbDevices | Where-Object {$_.kind -eq 'ntpods' -and $_.serial -eq $Target.serial -and $_.pcm_port -and (Test-NTPodsFirmwareLocation $_.location_paths $selected.device.location_paths)})
        if($matches.Count -gt 1){throw 'Multiple NTPods devices matched after flashing. Reconnect only the selected dongle.'}
        if($matches.Count -eq 1){return [PSCustomObject]@{serial=$Target.serial;bootloader_serial=$selected.device.serial;instance_id=$matches[0].instance_id;location_paths=@($matches[0].location_paths);version=$bundle.version;sha256=$bundle.sha256}}
        Wait-NTPodsFirmwarePoll
    } while((Get-NTPodsFirmwareClock) -lt $deadline)
    throw 'Firmware was copied, but the selected NTPods dongle did not return within 30 seconds. Unplug and reconnect it. If its bootloader remains visible, refresh and retry the verified recovery target.'
}
