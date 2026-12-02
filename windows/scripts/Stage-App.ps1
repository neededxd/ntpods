[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
$project = Split-Path -Parent $PSScriptRoot
$dist = Join-Path $project 'dist'
$daemon = Join-Path $project 'daemon\target\release\ntpodsd.exe'
$vendor = Join-Path $project 'daemon\vendor\ffmpeg'
$archive = Join-Path $project 'tools\downloads\ffmpeg-7.1.zip'
$archiveHash = '0f376f96fb38554ccefb1b2ae9c7c6a7b351f0e60a372b38262c320e8392c5d0'
$runtimeNames = @('avcodec-61.dll', 'avutil-59.dll', 'swresample-5.dll')
$winuiSource = Join-Path $project 'winui\NTPods.WinUI\bin\x64\Release\net10.0-windows10.0.19041.0\win-x64'
function Assert-File([string]$Path) {
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf) -or (Get-Item -LiteralPath $Path).Length -eq 0) {
        throw "Required build output is missing or empty: $Path"
    }
}
function Copy-ChangedFile([string]$Source, [string]$Destination) {
    # A manifest refresh must work while identical executables/DLLs are loaded.
    # A changed, locked binary still fails rather than leaving a mixed build.
    if ((Test-Path -LiteralPath $Destination -PathType Leaf) -and
        (Get-FileHash -LiteralPath $Source -Algorithm SHA256).Hash -eq
        (Get-FileHash -LiteralPath $Destination -Algorithm SHA256).Hash) { return }
    Copy-Item -LiteralPath $Source -Destination $Destination -Force
}
Assert-File $daemon
Assert-File $archive
Assert-File (Join-Path (Split-Path -Parent $project) 'LICENSE')
Assert-File (Join-Path $vendor 'LICENSE-ffmpeg.txt')
foreach ($relative in @('NTPods-IF820.exe', 'winui\ntpods-winui.exe', 'winui\ntpods-winui.dll',
    'winui\ntpods-winui.deps.json', 'winui\ntpods-winui.runtimeconfig.json', 'winui\ntpods-winui.pri',
    'winui\Microsoft.ui.xaml.dll', 'winui\Microsoft.WindowsAppRuntime.Bootstrap.dll')) {
    Assert-File (Join-Path $dist $relative)
}
if ((Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash -ne $archiveHash) { throw 'Pinned FFmpeg archive hash mismatch.' }
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = [IO.Compression.ZipFile]::OpenRead($archive)
try {
    foreach ($name in $runtimeNames) {
        $source = Join-Path $vendor ('bin\' + $name)
        Assert-File $source
        $entries = @($zip.Entries | Where-Object { $_.FullName.EndsWith('/bin/' + $name, [StringComparison]::Ordinal) })
        if ($entries.Count -ne 1) { throw "Pinned archive has an unexpected runtime entry count for $name" }
        $stream = $entries[0].Open()
        $sha = [Security.Cryptography.SHA256]::Create()
        try { $expected = [BitConverter]::ToString($sha.ComputeHash($stream)).Replace('-', '') }
        finally { $sha.Dispose(); $stream.Dispose() }
        if ((Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash -ne $expected) { throw "FFmpeg runtime differs from the verified archive: $name" }
    }
} finally { $zip.Dispose() }

# Validate every staged WinUI runtime/resource against the final build output.
# This catches incomplete copying and a stale app build before publishing hashes.
Assert-File (Join-Path $winuiSource 'ntpods-winui.dll')
foreach ($file in Get-ChildItem -LiteralPath $winuiSource -File -Recurse) {
    $relative = $file.FullName.Substring($winuiSource.Length).TrimStart('\')
    $staged = Join-Path (Join-Path $dist 'winui') $relative
    Assert-File $staged
    if ((Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash -ne (Get-FileHash -LiteralPath $staged -Algorithm SHA256).Hash) {
        throw "Staged WinUI file differs from the final build: $relative. Run Build-WinUI.ps1 -Stage."
    }
}
Copy-ChangedFile $daemon (Join-Path $dist 'ntpodsd.exe')
foreach ($name in $runtimeNames) { Copy-ChangedFile (Join-Path $vendor ('bin\' + $name)) (Join-Path $dist $name) }
$licenses = Join-Path $dist 'licenses'
[IO.File]::WriteAllText((Join-Path $dist 'START-NTPods.cmd'),"@echo off`r`nstart `"`" `"%~dp0winui\ntpods-winui.exe`" --show`r`n",[Text.Encoding]::ASCII)
[IO.File]::WriteAllText((Join-Path $dist 'START-HERE.txt'),@'
NTPods for the Ezurio 450-00185 IF820 USB dongle

Extract this entire archive, then run START-NTPods.cmd.
Keep the app files together; the executable uses the included Windows runtimes.

For first-time setup, connect the dongle, open NTPods Settings and choose
Flash USB dongle. The app includes the bridge firmware, radio firmware and
setup tools. Follow the on-screen steps; keep the dongle plugged in throughout.
Factory conversion saves a local backup before programming.

After setup, choose Pair / re-pair AirPods in NTPods. Select NTPods IF820 Audio
as the Windows sound output and input. Keep NTPods running for audio.

This portable user-mode package does not require disabling Secure Boot or
installing NTPods kernel drivers. Settings includes a Debug log window.
Third-party notices are in licenses and in the embedded setup bundle.
'@,[Text.UTF8Encoding]::new($false))
[void](New-Item -ItemType Directory -Path $licenses -Force)
Copy-ChangedFile (Join-Path (Split-Path -Parent $project) 'LICENSE') (Join-Path $licenses 'NTPods-GPL-3.0.txt')
Copy-ChangedFile (Join-Path $vendor 'LICENSE-ffmpeg.txt') (Join-Path $licenses 'LICENSE-ffmpeg.txt')
$hostNotices = Join-Path $project 'if820\THIRD-PARTY-NOTICES.md'
Assert-File $hostNotices
Copy-ChangedFile $hostNotices (Join-Path $licenses 'IF820-THIRD-PARTY-NOTICES.md')
$componentLicenses = @{
    'BTstack-LICENSE.txt' = 'if820\deps\btstack\LICENSE'
    'FDK-AAC-NOTICE.txt' = 'third-party\fdk-aac\NOTICE'
    'RNNoise-NOTICES.txt' = 'if820\licenses\RNNoise-NOTICES.txt'
    'LDAC-wrapper-LICENSE.txt' = 'third-party\ldacBT\LICENSE'
    'LDAC-LICENSE.txt' = 'third-party\ldacBT\libldac\LICENSE'
}
foreach ($name in $componentLicenses.Keys) {
    $source = Join-Path $project $componentLicenses[$name]
    Assert-File $source
    Copy-ChangedFile $source (Join-Path $licenses $name)
}
$files = @(Get-ChildItem -LiteralPath $dist -File -Recurse | Sort-Object FullName | ForEach-Object {
    $relative = $_.FullName.Substring($dist.Length).TrimStart('\').Replace('\', '/')
    if ($relative -notin @('app-manifest.json', 'SHA256SUMS.txt')) {
        [ordered]@{ path = $relative; bytes = $_.Length; sha256 = (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant() }
    }
})
$manifest = [ordered]@{
    schemaVersion = 1
    product = 'NTPods with IF820 user-mode transport'
    createdUtc = [DateTime]::UtcNow.ToString('o')
    architecture = 'Windows x64'
    transportModes = @('auto', 'if820', 'windows')
    ffmpegSourceArchiveSha256 = $archiveHash
    files = $files
}
$manifest | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $dist 'app-manifest.json') -Encoding UTF8
$files | ForEach-Object { $_.sha256 + '  ' + $_.path } | Set-Content -LiteralPath (Join-Path $dist 'SHA256SUMS.txt') -Encoding ASCII
Write-Output ("Staged and hashed {0} files in {1}" -f $files.Count, $dist)
