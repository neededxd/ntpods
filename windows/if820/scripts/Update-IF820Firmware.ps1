# SPDX-License-Identifier: MIT
[CmdletBinding()]
param(
    [ValidateSet('Inspect','Flash','InspectBootloader')][string]$Action='Inspect',
    [string]$BundleRoot=(Split-Path -Parent $PSScriptRoot),
    [string]$TargetJson,
    [ValidatePattern('^[0-9a-fA-F]{64}$')][string]$ExpectedSha256
)
$ErrorActionPreference='Stop'
Set-StrictMode -Version 2.0
[Console]::OutputEncoding=[Text.UTF8Encoding]::new($false)
. (Join-Path $PSScriptRoot 'Firmware-UpdateHelpers.ps1')
function Write-SetupEvent($Value){[Console]::WriteLine(($Value|ConvertTo-Json -Depth 8 -Compress))}
$lock=$null;$owned=$false
try {
    $bundle=Get-NTPodsFirmwareBundle $BundleRoot
    if($Action -eq 'Inspect') {
        Write-SetupEvent ([ordered]@{event='inspection';firmware=@{version=$bundle.version;sha256=$bundle.sha256;board=$bundle.board;bytes=$bundle.bytes};targets=@(Get-NTPodsFirmwareTargets)})
        exit 0
    }
    if(-not $TargetJson -or -not (Test-Path -LiteralPath $TargetJson -PathType Leaf)){throw 'A reviewed dongle target is required. Refresh the setup device list.'}
    if((Get-Item -LiteralPath $TargetJson).Length -gt 65536){throw 'The selected dongle description is too large.'}
    $target=Get-Content -LiteralPath $TargetJson -Raw | ConvertFrom-Json -ErrorAction Stop
    Assert-NTPodsFirmwareTarget $target
    if($Action -eq 'InspectBootloader') {
        $boot=Wait-NTPodsFirmwareBootloader $target
        Write-SetupEvent ([ordered]@{event='bootloader';target=$boot.device;volume=$boot.volume})
        exit 0
    }
    if(-not $ExpectedSha256){throw 'The reviewed firmware checksum is required before flashing.'}
    $lock=[Threading.Mutex]::new($false,'Local\NTPods.IF820.FirmwareUpdate')
    try{$owned=$lock.WaitOne(0)}catch [Threading.AbandonedMutexException]{$owned=$true}
    if(-not $owned){throw 'Another firmware update is already in progress. Wait for it to finish.'}
    $result=Invoke-NTPodsFirmwareUpdate -Target $target -BundleRoot $BundleRoot -ExpectedSha256 $ExpectedSha256 -Progress {
        param($stage,$message)
        Write-SetupEvent ([ordered]@{event='progress';stage=$stage;message=$message})
    }
    Write-SetupEvent ([ordered]@{event='complete';message='Firmware copied and the selected NTPods USB dongle returned.';target=$result})
} catch {
    Write-SetupEvent ([ordered]@{event='error';message=$_.Exception.Message})
    exit 1
} finally {
    if($owned){$lock.ReleaseMutex()}
    if($null -ne $lock){$lock.Dispose()}
}
