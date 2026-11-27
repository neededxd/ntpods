# Downloads and verifies the pinned upstream image. Does not access a board.
[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$projectDir = Split-Path -Parent $PSScriptRoot
$lock = Get-Content -LiteralPath (Join-Path $projectDir 'dependencies.lock.json') -Raw | ConvertFrom-Json
$recovery = $lock.firmware.recovery
if ($recovery.file -notmatch '^[^<>:"/\\|?*]+\.uf2$' -or [IO.Path]::GetFileName($recovery.file) -ne $recovery.file -or $recovery.sha256 -notmatch '^[0-9a-f]{64}$') {
    throw 'Invalid pinned recovery filename or digest.'
}
$distDir = Join-Path $projectDir 'dist'
$null = New-Item -ItemType Directory -Path $distDir -Force
$output = Join-Path $distDir $recovery.file
if (-not (Test-Path -LiteralPath $output)) {
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
    $partial = $output + '.download'
    Invoke-WebRequest -UseBasicParsing -Uri $recovery.url -OutFile $partial
    if ((Get-FileHash -LiteralPath $partial -Algorithm SHA256).Hash -ine $recovery.sha256) { throw 'Recovery firmware checksum mismatch; file was not installed.' }
    Move-Item -LiteralPath $partial -Destination $output
}
if ((Get-FileHash -LiteralPath $output -Algorithm SHA256).Hash -ine $recovery.sha256) { throw 'Existing recovery image has the wrong digest; leave it aside before retrying.' }
$manifest = [ordered]@{
    schemaVersion = 1
    board = 'pico2_w'
    firmware = [ordered]@{
        file = $recovery.file
        sha256 = $recovery.sha256
        source = $lock.firmware.url
        version = 'upstream-v1.0.0'
    }
}
$manifestPath = Join-Path $distDir 'upstream-manifest.json'
$manifest | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $manifestPath -Encoding UTF8
& (Join-Path $PSScriptRoot 'Flash-Pico.ps1') -ManifestPath $manifestPath -VerifyOnly
Write-Host 'Recovery image ready and validated. No board was flashed.'
