[CmdletBinding()]
param()
$ErrorActionPreference='Stop'
$project=Split-Path -Parent $PSScriptRoot
$dist=Join-Path $project 'dist'
$firmware=Join-Path $dist 'NTPods-IF820-Bridge.uf2'
$hostExe=Join-Path $dist 'NTPods-IF820.exe'
$firmwareHash=(Get-FileHash -LiteralPath $firmware -Algorithm SHA256).Hash.ToLowerInvariant()
$hostHash=(Get-FileHash -LiteralPath $hostExe -Algorithm SHA256).Hash.ToLowerInvariant()
$cmake=Get-Content -LiteralPath (Join-Path $project 'firmware\CMakeLists.txt') -Raw
$versionMatch=[regex]::Match($cmake,'pico_set_program_version\(ntpods_if820_bridge\s+"([0-9]+\.[0-9]+\.[0-9]+)"\)')
if (-not $versionMatch.Success) { throw 'Bridge version is missing from CMakeLists.txt.' }
$manifest=[ordered]@{
    schemaVersion=1
    board='ezurio-450-00185-rp2040-cyw20820'
    version=$versionMatch.Groups[1].Value
    createdUtc=[DateTime]::UtcNow.ToString('o')
    firmware=[ordered]@{file='NTPods-IF820-Bridge.uf2';sha256=$firmwareHash;family='RP2040';usbVid='CAFE';usbPid='4012'}
    host=[ordered]@{file='NTPods-IF820.exe';sha256=$hostHash;architecture='Windows x64';runtime='static'}
    bluetoothController=[ordered]@{firmware='Ezurio HCI 1.0.0 internal antenna';sha256='54dee38eecdf13456016d5d52782ab335b307d154067b7d54fad4c228b13a27b'}
    btstackCommit='9edb5d82ea6ec4466a393415d65030929330acdf'
    picoSdkVersion='2.1.1'
    protocolVersion=1
}
$manifest | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $dist 'firmware-manifest.json') -Encoding UTF8
@("$firmwareHash  NTPods-IF820-Bridge.uf2","$hostHash  NTPods-IF820.exe") | Set-Content -LiteralPath (Join-Path $dist 'SHA256SUMS.txt') -Encoding ASCII
