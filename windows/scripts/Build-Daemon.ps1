[CmdletBinding()]
param([switch]$Test)
$ErrorActionPreference = 'Stop'
$project = Split-Path -Parent $PSScriptRoot
$env:CARGO_HOME = Join-Path $project 'tools\cargo'
$env:RUSTUP_HOME = Join-Path $project 'tools\rustup'
$env:RUSTFLAGS = '-C target-feature=+crt-static'
$cargo = Join-Path $env:CARGO_HOME 'bin\cargo.exe'
if (-not (Test-Path -LiteralPath $cargo)) { throw 'Run scripts\Prepare-BuildTools.ps1 first.' }
$manifest = Join-Path $project 'daemon\Cargo.toml'
$env:PATH = (Join-Path $project 'daemon\vendor\ffmpeg\bin') + ';' + $env:PATH
if ($Test) {
    & $cargo test --locked --release --manifest-path $manifest
} else {
    & $cargo build --locked --release --manifest-path $manifest
}
if ($LASTEXITCODE -ne 0) { throw 'NTPods daemon build/test failed.' }
if (-not $Test) { Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $project 'daemon\target\release\ntpodsd.exe') }
