# SPDX-License-Identifier: MIT
[CmdletBinding()]
param()
$ErrorActionPreference='Stop'
Set-StrictMode -Version 2.0
. (Join-Path $PSScriptRoot '..\scripts\Firmware-UpdateHelpers.ps1')
$script:checks=0
function Assert-Test([bool]$Pass,[string]$Name){if(-not $Pass){throw "Firmware updater test failed: $Name"};$script:checks++}
function Assert-Rejected([scriptblock]$Action,[string]$Name){$rejected=$false;try{& $Action|Out-Null}catch{$rejected=$true};Assert-Test $rejected $Name}
function Clone-Object($Value){return ($Value|ConvertTo-Json -Depth 8|ConvertFrom-Json)}
$fixtureRoot=Join-Path ([IO.Path]::GetTempPath()) ('ntpods-firmware-bundle-'+[Guid]::NewGuid().ToString('N'))
[void][IO.Directory]::CreateDirectory($fixtureRoot)
$fixtureImage=Join-Path $fixtureRoot 'bridge.uf2';$fixtureManifest=Join-Path $fixtureRoot 'firmware.json'
$bytes=New-Object byte[] 512
foreach($word in @(@(0,0x0A324655),@(4,[Convert]::ToUInt32('9E5D5157',16)),@(8,0x2000),@(12,0x10000000),@(16,256),@(20,0),@(24,1),@(28,[Convert]::ToUInt32('E48BFF56',16)),@(508,0x0AB16F30))) {
    [BitConverter]::GetBytes([uint32]$word[1]).CopyTo($bytes,[int]$word[0])
}
try {
    [IO.File]::WriteAllBytes($fixtureImage,$bytes)
    $manifest=[PSCustomObject]@{schemaVersion=1;board='ezurio-450-00185-rp2040-cyw20820';version='0.2.0';firmware=[PSCustomObject]@{file='bridge.uf2';sha256=(Get-FileHash $fixtureImage -Algorithm SHA256).Hash;bytes=512;family='RP2040';usbVid='CAFE';usbPid='4012'}}
    [IO.File]::WriteAllText($fixtureManifest,($manifest|ConvertTo-Json -Depth 4))
    Assert-Test ((Get-NTPodsFirmwareBundle $fixtureRoot).version -eq '0.2.0') 'bundled UF2 and target manifest match'
    foreach($mutation in @(@('board','pico'),@('version','unknown'),@('schemaVersion',2))) {
        $changed=Clone-Object $manifest;$changed.($mutation[0])=$mutation[1]
        [IO.File]::WriteAllText($fixtureManifest,($changed|ConvertTo-Json -Depth 4))
        Assert-Rejected {Get-NTPodsFirmwareBundle $fixtureRoot} ('invalid bundle '+$mutation[0])
    }
    foreach($mutation in @(@('file','..\bridge.uf2'),@('bytes',1024),@('family','RP2350'),@('usbPid','0003'),@('sha256',('0'*64)))) {
        $changed=Clone-Object $manifest;$changed.firmware.($mutation[0])=$mutation[1]
        [IO.File]::WriteAllText($fixtureManifest,($changed|ConvertTo-Json -Depth 4))
        Assert-Rejected {Get-NTPodsFirmwareBundle $fixtureRoot} ('invalid firmware '+$mutation[0])
    }
} finally {
    foreach($file in @($fixtureImage,$fixtureManifest)){if([IO.File]::Exists($file)){[IO.File]::Delete($file)}}
    [IO.Directory]::Delete($fixtureRoot)
}
$app=[PSCustomObject]@{kind='ntpods';serial='1122334455667788';instance_id='USB\VID_CAFE&PID_4012\1122334455667788';location_paths=@('PCIROOT(0)#PCI(1400)#USBROOT(0)#USB(4)');pcm_port='COM10'}
$stock=[PSCustomObject]@{kind='factory';serial=$app.serial;instance_id='USB\VID_3016&PID_0008\1122334455667788';location_paths=@($app.location_paths);pcm_port=$null}
$boot=[PSCustomObject]@{kind='bootloader';serial='ABCD01234567';instance_id='USB\VID_2E8A&PID_0003\ABCD01234567';location_paths=@($app.location_paths);pcm_port=$null}
$volume=[PSCustomObject]@{Root='Z:\';DiskNumber=7;UniqueId='verified-test-volume';Serial=$boot.serial;DriveLetter='Z'}
Assert-NTPodsFirmwareTarget $app
Assert-NTPodsFirmwareTarget $stock
Assert-Test (Test-NTPodsFirmwareLocation @('USB(4)') @('usb(4)')) 'physical location comparison ignores case'
Assert-Test (-not (Test-NTPodsFirmwareLocation @('USB(4)') @('USB(5)'))) 'different physical port rejected'
Assert-Test (-not (Test-NTPodsFirmwareLocation @('') @(''))) 'empty physical location rejected'
Assert-Test ($null -ne (Resolve-NTPodsFirmwareApplication $app @($app))) 'exact application selected'
$other=Clone-Object $app;$other.serial='9999';$other.instance_id='USB\VID_CAFE&PID_4012\9999'
Assert-Test ($null -eq (Resolve-NTPodsFirmwareApplication $app @($other))) 'different serial ignored'
$other=Clone-Object $app;$other.location_paths=@('USB(7)')
Assert-Test ($null -eq (Resolve-NTPodsFirmwareApplication $app @($other))) 'same serial on different port ignored'
Assert-Rejected {Resolve-NTPodsFirmwareApplication $app @($app,$app)} 'duplicate application rejected'
$other=Clone-Object $stock;$other.instance_id=$app.instance_id
Assert-Rejected {Assert-NTPodsFirmwareTarget $other} 'factory target cannot use application VID'
$other=Clone-Object $app;$other.instance_id='USB\VID_CAFE&PID_4012&MI_02\1122334455667788'
Assert-Rejected {Assert-NTPodsFirmwareTarget $other} 'interface cannot substitute for physical USB parent'
$other=Clone-Object $app;$other.location_paths=@()
Assert-Rejected {Assert-NTPodsFirmwareTarget $other} 'missing physical location rejected'
Assert-Test ((Resolve-NTPodsFirmwareBootloader $stock @($boot)).serial -eq $boot.serial) 'factory transition resolves exact physical bootloader'
$other=Clone-Object $boot;$other.location_paths=@('USB(5)')
Assert-Test ($null -eq (Resolve-NTPodsFirmwareBootloader $stock @($other))) 'unrelated bootloader ignored'
Assert-Rejected {Resolve-NTPodsFirmwareBootloader $stock @($boot,$boot)} 'ambiguous bootloader rejected'
$prepared=Clone-Object $stock;$prepared.kind='prepared';$prepared|Add-Member bootloader_serial $boot.serial
Assert-Test ((Resolve-NTPodsFirmwareBootloader $prepared @($boot)).serial -eq $boot.serial) 'prepared radio target resolves exact bootloader'
$other=Clone-Object $boot;$other.serial='AAAA';$other.instance_id='USB\VID_2E8A&PID_0003\AAAA'
Assert-Rejected {Resolve-NTPodsFirmwareBootloader $prepared @($other)} 'prepared serial substitution rejected'

# All hardware, file-copy and persistence entry points below are fake. The
# production state machine still performs its real identity/deadline checks.
$script:fakeDevices=@();$script:identities=@();$script:phase='app';$script:entered=0;$script:writes=0;$script:saved=0
$script:clock=[DateTime]'2026-01-01T00:00:00Z';$script:dropVolume=$false;$script:volumeReads=0;$script:replaceVolume=$false
$script:bundleReads=0;$script:replaceImage=$false;$script:hostRunning=$false;$script:failReturn=$false
$script:hash='a'*64
function Get-NTPodsFirmwareBundle {
    param([string]$BundleRoot)
    $script:bundleReads++
    $hash=$script:hash;if($script:replaceImage -and $script:bundleReads -gt 1){$hash='b'*64}
    [PSCustomObject]@{version='0.2.0';sha256=$hash;board='ezurio-450-00185-rp2040-cyw20820';image=[PSCustomObject]@{Path='test-bundle\bridge.uf2'}}
}
function Get-NTPodsFirmwareUsbDevices {
    if($script:fakeDevices.Count){return $script:fakeDevices}
    if($script:phase -eq 'app'){return $app}
    if($script:phase -eq 'boot'){return $boot}
    if($script:phase -eq 'returned' -and -not $script:failReturn){return $app}
}
function Get-NTPodsFirmwareIdentities {return $script:identities}
function Get-NTPodsBootVolume {
    param([string]$Serial)
    $script:volumeReads++
    if($script:dropVolume){return $null}
    $answer=Clone-Object $volume
    if($script:replaceVolume -and $script:volumeReads -gt 1){$answer.UniqueId='changed-volume'}
    return $answer
}
function Get-Process {[CmdletBinding()]param([string]$Name) if($script:hostRunning){[PSCustomObject]@{Id=123}}}
function Get-NTPodsFirmwareClock {return $script:clock}
function Wait-NTPodsFirmwarePoll {$script:clock=$script:clock.AddSeconds(5)}
function Enter-NTPodsFirmwareBootloader {param([string]$PcmPort) Assert-Test ($PcmPort -eq $app.pcm_port) 'only selected PCM port touched';$script:entered++;$script:phase='boot'}
function Save-NTPodsFirmwareIdentity {param($Target,$Bootloader) $script:saved++;Assert-Test ($Target.serial -eq $app.serial -and $Bootloader.serial -eq $boot.serial) 'record exact app-to-boot mapping'}
function Copy-Item {[CmdletBinding()]param([string]$LiteralPath,[string]$Destination) Assert-Test ($LiteralPath -eq 'test-bundle\bridge.uf2' -and $Destination -eq 'Z:\bridge.uf2') 'only bundled image and verified volume copied';$script:writes++;$script:phase='returned'}
$progress={param($stage,$message)}
$result=Invoke-NTPodsFirmwareUpdate $app 'test-bundle' $script:hash $progress
Assert-Test ($script:entered -eq 1 -and $script:writes -eq 1 -and $script:saved -eq 1 -and $result.serial -eq $app.serial) 'normal firmware update completes once'
$script:phase='app';$script:bundleReads=0;$script:entered=0;$script:writes=0
Assert-Rejected {Invoke-NTPodsFirmwareUpdate $app 'test-bundle' ('b'*64) $progress} 'reviewed hash mismatch stops before reset'
Assert-Test ($script:entered -eq 0 -and $script:writes -eq 0) 'hash mismatch never touches USB'
$script:hostRunning=$true
Assert-Rejected {Invoke-NTPodsFirmwareUpdate $app 'test-bundle' $script:hash $progress} 'active audio host rejected'
$script:hostRunning=$false
$script:fakeDevices=@($app,$boot)
Assert-Rejected {Invoke-NTPodsFirmwareUpdate $app 'test-bundle' $script:hash $progress} 'pre-existing bootloader blocks ambiguous transition'
Assert-Test ($script:entered -eq 0 -and $script:writes -eq 0) 'busy and ambiguous states never touch USB'
$script:fakeDevices=@();$script:replaceImage=$true;$script:bundleReads=0
Assert-Rejected {Invoke-NTPodsFirmwareUpdate $app 'test-bundle' $script:hash $progress} 'image changed after reset rejected'
Assert-Test ($script:writes -eq 0) 'changed image never copied'
$script:replaceImage=$false;$script:phase='app';$script:bundleReads=0;$script:replaceVolume=$true;$script:volumeReads=0
Assert-Rejected {Invoke-NTPodsFirmwareUpdate $app 'test-bundle' $script:hash $progress} 'volume replaced before copy rejected'
Assert-Test ($script:writes -eq 0) 'changed volume never copied'
$script:replaceVolume=$false;$script:phase='app';$script:bundleReads=0;$script:dropVolume=$true
Assert-Rejected {Invoke-NTPodsFirmwareUpdate $app 'test-bundle' $script:hash $progress} 'bootloader mount timeout bounded'
Assert-Test ($script:writes -eq 0) 'missing volume never copied'
$script:dropVolume=$false;$script:phase='app';$script:bundleReads=0;$script:failReturn=$true
Assert-Rejected {Invoke-NTPodsFirmwareUpdate $app 'test-bundle' $script:hash $progress} 'post-write return timeout reported'
Assert-Test ($script:writes -eq 1) 'post-write timeout does not repeat copy'
$script:failReturn=$false;$script:phase='boot';$script:bundleReads=0;$script:writes=0;$script:entered=0
$result=Invoke-NTPodsFirmwareUpdate $prepared 'test-bundle' $script:hash $progress
Assert-Test ($script:entered -eq 0 -and $script:writes -eq 1 -and $result.serial -eq $app.serial) 'prepared factory flow writes without PCM touch'
$script:phase='boot';$script:writes=0
$recovery=Clone-Object $boot;$recovery.serial=$app.serial;$recovery|Add-Member bootloader_serial $boot.serial
Assert-Rejected {Invoke-NTPodsFirmwareUpdate $recovery 'test-bundle' $script:hash $progress} 'unknown cold bootloader rejected'
Assert-Test ($script:writes -eq 0) 'unknown bootloader never written'
$script:identities=@([PSCustomObject]@{serial=$app.serial;bootloader_serial=$boot.serial})
$result=Invoke-NTPodsFirmwareUpdate $recovery 'test-bundle' $script:hash $progress
Assert-Test ($script:writes -eq 1 -and $result.serial -eq $app.serial) 'known cold bootloader recovered'
$script:fakeDevices=@($boot);$script:identities=@()
$targets=@(Get-NTPodsFirmwareTargets)
Assert-Test ($targets.Count -eq 1 -and -not $targets[0].trusted -and $targets[0].message) 'unknown bootloader inspection offers no flash'
$script:identities=@([PSCustomObject]@{serial=$app.serial;bootloader_serial=$boot.serial})
$targets=@(Get-NTPodsFirmwareTargets)
Assert-Test ($targets[0].trusted -and $targets[0].serial -eq $app.serial) 'known bootloader inspection restores application identity'
Write-Output "IF820 firmware transition tests passed ($script:checks checks; mocked devices and no firmware writes)."
