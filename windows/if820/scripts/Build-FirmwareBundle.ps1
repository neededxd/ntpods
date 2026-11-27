# Build the offline setup payload embedded in the WinUI assembly. No device access.
[CmdletBinding()]
param([Alias('PicoProject')][string]$ToolchainRoot,[string]$VendorSource,[switch]$SkipFirmwareBuild,[switch]$SkipHelperBuild)
$ErrorActionPreference='Stop'
Set-StrictMode -Version Latest
$project=Split-Path -Parent $PSScriptRoot
if (-not $ToolchainRoot) { $ToolchainRoot=Join-Path (Split-Path -Parent $project) 'toolchains/pico' }
$dist=Join-Path $project 'dist'
$work=Join-Path $project ('build-setup-bundle\'+[Guid]::NewGuid().ToString('N'))
$downloads=Join-Path $project 'tools\setup-downloads'
[void](New-Item -ItemType Directory -Force -Path $work,$dist,$downloads)
function Write-Json([string]$Path,$Value) {
    [IO.File]::WriteAllText($Path,($Value|ConvertTo-Json -Depth 12),[Text.UTF8Encoding]::new($false))
}
function Add-File([string]$Source,[string]$Relative) {
    if (-not (Test-Path -LiteralPath $Source -PathType Leaf)) {throw "Missing setup input: $Source"}
    $destination=Join-Path $work $Relative
    [void](New-Item -ItemType Directory -Path (Split-Path -Parent $destination) -Force)
    Copy-Item -LiteralPath $Source -Destination $destination -Force
}
function Hash([string]$Path) { (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant() }
function Vendor-Asset([string]$LocalRelative,[string]$Name,[string]$FileHash,[string]$Url,[string]$ZipHash,[string]$ZipName) {
    $target=Join-Path $work ('vendor\'+$Name)
    [void](New-Item -ItemType Directory -Path (Split-Path -Parent $target) -Force)
    if ($VendorSource -and (Test-Path -LiteralPath (Join-Path $VendorSource $LocalRelative))) {
        Copy-Item -LiteralPath (Join-Path $VendorSource $LocalRelative) -Destination $target
    } else {
        $archive=Join-Path $downloads $ZipName
        if (-not (Test-Path -LiteralPath $archive)) {
            [Net.ServicePointManager]::SecurityProtocol=[Net.SecurityProtocolType]::Tls12
            Invoke-WebRequest -UseBasicParsing -Uri $Url -OutFile ($archive+'.download')
            if ((Hash ($archive+'.download')) -ne $ZipHash) {throw "Vendor archive hash mismatch: $ZipName"}
            Move-Item -LiteralPath ($archive+'.download') -Destination $archive -Force
        }
        if ((Hash $archive) -ne $ZipHash) {throw "Vendor archive hash mismatch: $ZipName"}
        $zip=[IO.Compression.ZipFile]::OpenRead($archive)
        try {
            $entries=@($zip.Entries|Where-Object {$_.Name -ceq $Name})
            if ($entries.Count -ne 1) {throw "Expected exactly one $Name in $ZipName"}
            $inputStream=$entries[0].Open();$outputStream=[IO.File]::Create($target)
            try {$inputStream.CopyTo($outputStream)} finally {$outputStream.Dispose();$inputStream.Dispose()}
        } finally {$zip.Dispose()}
    }
    if ((Hash $target) -ne $FileHash) {throw "Unmodified vendor file hash mismatch: $Name"}
}
Add-Type -AssemblyName System.IO.Compression.FileSystem
if (-not $SkipFirmwareBuild) {
    & (Join-Path $PSScriptRoot 'Build-Firmware.ps1') -ToolchainRoot $ToolchainRoot
    & (Join-Path $PSScriptRoot 'Build-BackupFirmware.ps1') -ToolchainRoot $ToolchainRoot
}
if (-not $SkipHelperBuild) { & (Join-Path $PSScriptRoot 'Build-SetupHelper.ps1') }
Add-File (Join-Path $dist 'NTPods-IF820-Bridge.uf2') 'bridge.uf2'
Add-File (Join-Path $dist 'IF820-RAM-Backup.uf2') 'factory\IF820-RAM-Backup.uf2'
Add-File (Join-Path $dist 'setup-helper\NTPods-DongleSetup.exe') 'NTPods-DongleSetup.exe'
foreach ($name in @('Update-IF820Firmware.ps1','Firmware-UpdateHelpers.ps1','Firmware-FlashHelpers.ps1','Copy-RecoveryImage.ps1')) {
    Add-File (Join-Path $PSScriptRoot $name) ('scripts\'+$name)
}
foreach ($file in Get-ChildItem -LiteralPath (Join-Path $dist 'setup-helper\licenses') -File -Recurse) {
    Add-File $file.FullName ('licenses\helper\'+$file.FullName.Substring((Join-Path $dist 'setup-helper\licenses').Length).TrimStart('\'))
}
foreach ($file in Get-ChildItem -LiteralPath (Join-Path $project 'licenses') -File) {Add-File $file.FullName ('licenses\'+$file.Name)}
Add-File (Join-Path $ToolchainRoot 'deps\pico-sdk\LICENSE.TXT') 'licenses\Pico-SDK-LICENSE.txt'
Add-File (Join-Path $ToolchainRoot 'deps\pico-sdk\lib\tinyusb\LICENSE') 'licenses\TinyUSB-LICENSE.txt'
Add-File (Join-Path (Split-Path -Parent (Split-Path -Parent $project)) 'LICENSE') 'licenses\NTPods-GPL-3.0.txt'
Vendor-Asset 'hci-v1.0.0\IF820_INT_ANT_HCI_download_v1.0.0.hex' 'IF820_INT_ANT_HCI_download_v1.0.0.hex' '54dee38eecdf13456016d5d52782ab335b307d154067b7d54fad4c228b13a27b' 'https://github.com/user-attachments/files/28354552/IF820_HCI_download_v1.0.0.zip' '8e5902c1a3653653727428976ce9746d5abec7f79793b0a2f583d8db0bf1a542' 'IF820_HCI_download_v1.0.0.zip'
Vendor-Asset 'flasher-v2.1.0\if820_flasher_cli.exe' 'if820_flasher_cli.exe' '004c0f5fac718911c45989d26054adf8fa0f4aada93d36dac6d6514a8f8a7d92' 'https://github.com/Ezurio/Vela_IF820_Firmware/releases/download/v1.4.18.18/if820_flasher_cli-Windows-v2.1.0.zip' '4145c145f5a2045323c2d32fef2fe5201abaace8e5441f5ad8e823d112ec8588' 'if820_flasher_cli-Windows-v2.1.0.zip'
$cmake=Get-Content -LiteralPath (Join-Path $project 'firmware\CMakeLists.txt') -Raw
$versionMatch=[regex]::Match($cmake,'pico_set_program_version\(ntpods_if820_bridge\s+"([0-9]+\.[0-9]+\.[0-9]+)"\)')
if (-not $versionMatch.Success) {throw 'Bridge version is missing from CMakeLists.txt.'}
$firmware=[ordered]@{file='bridge.uf2';sha256=(Hash (Join-Path $work 'bridge.uf2'));bytes=(Get-Item (Join-Path $work 'bridge.uf2')).Length;family='RP2040';usbVid='CAFE';usbPid='4012'}
$payload=[ordered]@{
    schemaVersion=1;board='ezurio-450-00185-rp2040-cyw20820';version=$versionMatch.Groups[1].Value;firmware=$firmware
    backup=[ordered]@{file='factory/IF820-RAM-Backup.uf2';sha256=(Hash (Join-Path $work 'factory\IF820-RAM-Backup.uf2'));bytes=(Get-Item (Join-Path $work 'factory\IF820-RAM-Backup.uf2')).Length}
    vendor=[ordered]@{
        hci=[ordered]@{file='vendor/IF820_INT_ANT_HCI_download_v1.0.0.hex';sha256='54dee38eecdf13456016d5d52782ab335b307d154067b7d54fad4c228b13a27b'}
        flasher=[ordered]@{file='vendor/if820_flasher_cli.exe';sha256='004c0f5fac718911c45989d26054adf8fa0f4aada93d36dac6d6514a8f8a7d92'}
    }
}
Write-Json (Join-Path $work 'firmware.json') $payload
. (Join-Path $PSScriptRoot 'Firmware-FlashHelpers.ps1')
$null=Test-NTPodsBridgeImage -Path (Join-Path $work 'bridge.uf2') -ManifestPath (Join-Path $work 'firmware.json')
$files=@(Get-ChildItem -LiteralPath $work -File -Recurse|Sort-Object FullName|ForEach-Object {
    [ordered]@{path=$_.FullName.Substring($work.Length+1).Replace('\','/');sha256=(Hash $_.FullName);bytes=$_.Length}
})
$archivePath=Join-Path $dist 'setup-bundle.zip'
$temporary=Join-Path (Split-Path -Parent $work) ((Split-Path -Leaf $work)+'.zip')
[IO.Compression.ZipFile]::CreateFromDirectory($work,$temporary,[IO.Compression.CompressionLevel]::Optimal,$false)
Move-Item -LiteralPath $temporary -Destination $archivePath -Force
Write-Json (Join-Path $dist 'setup-manifest.json') ([ordered]@{schemaVersion=1;board=$payload.board;version=$payload.version;firmware=$firmware;archiveSha256=(Hash $archivePath);files=$files})
Write-Output ("Embedded setup payload: {0} files, {1:N0} bytes, bridge {2}" -f $files.Count,(Get-Item $archivePath).Length,$payload.version)
