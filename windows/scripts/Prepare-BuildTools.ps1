[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
$project = Split-Path -Parent $PSScriptRoot
$downloads = Join-Path $project 'tools\downloads'
[void](New-Item -ItemType Directory -Force -Path $downloads)
$env:CARGO_HOME = Join-Path $project 'tools\cargo'
$env:RUSTUP_HOME = Join-Path $project 'tools\rustup'
function Receive-File([string]$Url, [string]$Path) {
    & curl.exe --fail --location --retry 2 --connect-timeout 15 --max-time 300 --output $Path $Url
    if ($LASTEXITCODE -ne 0) { throw "Download failed: $Url" }
}
$rustup = Join-Path $downloads 'rustup-init.exe'
$rustupHash = $rustup + '.sha256'
if (-not (Test-Path -LiteralPath (Join-Path $env:CARGO_HOME 'bin\cargo.exe'))) {
    Receive-File 'https://static.rust-lang.org/rustup/dist/x86_64-pc-windows-msvc/rustup-init.exe' $rustup
    Receive-File 'https://static.rust-lang.org/rustup/dist/x86_64-pc-windows-msvc/rustup-init.exe.sha256' $rustupHash
    $expected = (Get-Content -LiteralPath $rustupHash).Split(' ')[0].Trim()
    if ((Get-FileHash -LiteralPath $rustup -Algorithm SHA256).Hash -ne $expected) { throw 'Rustup SHA256 mismatch.' }
    & $rustup -y --no-modify-path --profile minimal --default-toolchain 1.100.0 --default-host x86_64-pc-windows-msvc
    if ($LASTEXITCODE -ne 0) { throw 'Local Rust toolchain setup failed.' }
}
$vendor = Join-Path $project 'daemon\vendor\ffmpeg'
if (-not (Test-Path -LiteralPath (Join-Path $vendor 'lib\avcodec.lib'))) {
    $archive = Join-Path $downloads 'ffmpeg-7.1.zip'
    $expected = '0f376f96fb38554ccefb1b2ae9c7c6a7b351f0e60a372b38262c320e8392c5d0'
    if (-not (Test-Path -LiteralPath $archive)) {
        Receive-File 'https://github.com/BtbN/FFmpeg-Builds/releases/download/autobuild-2026-07-31-14-10/ffmpeg-n7.1.5-12-g1fdbca85aa-win64-lgpl-shared-7.1.zip' $archive
    }
    if ((Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash -ne $expected) { throw 'FFmpeg SHA256 mismatch.' }
    $extract = Join-Path $downloads 'ffmpeg-7.1'
    Expand-Archive -LiteralPath $archive -DestinationPath $extract -Force
    $source = Get-ChildItem -LiteralPath $extract -Directory | Where-Object { Test-Path -LiteralPath (Join-Path $_.FullName 'lib\avcodec.lib') } | Select-Object -First 1
    if (-not $source) { throw 'Unexpected FFmpeg archive structure.' }
    foreach ($dir in @('include', 'lib', 'bin')) { [void](New-Item -ItemType Directory -Force -Path (Join-Path $vendor $dir)) }
    foreach ($name in @('libavcodec', 'libavutil', 'libswresample')) {
        Copy-Item -LiteralPath (Join-Path $source.FullName ('include\' + $name)) -Destination (Join-Path $vendor 'include') -Recurse -Force
    }
    foreach ($name in @('avcodec', 'avutil', 'swresample')) {
        Copy-Item -LiteralPath (Join-Path $source.FullName ('lib\' + $name + '.lib')) -Destination (Join-Path $vendor 'lib') -Force
    }
    foreach ($name in @('avcodec-61.dll', 'avutil-59.dll', 'swresample-5.dll')) {
        Copy-Item -LiteralPath (Join-Path $source.FullName ('bin\' + $name)) -Destination (Join-Path $vendor 'bin') -Force
    }
}
Write-Output 'Local Rust and pinned FFmpeg build prerequisites are ready.'
