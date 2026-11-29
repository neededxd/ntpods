[CmdletBinding()]
param([switch]$Test)
$ErrorActionPreference = 'Stop'
$project = Split-Path -Parent $PSScriptRoot
$cargo = Join-Path $project 'tools\cargo\bin\cargo.exe'
if (-not (Test-Path -LiteralPath $cargo)) { throw 'Run scripts\Prepare-BuildTools.ps1 first.' }
$manifest = Join-Path $project 'daemon\Cargo.toml'
$saved = @{}
foreach ($name in @('CARGO_HOME', 'RUSTUP_HOME', 'RUSTFLAGS', 'CFLAGS_x86_64_pc_windows_msvc', 'PATH')) {
    $saved[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
}
try {
    $env:CARGO_HOME = Join-Path $project 'tools\cargo'
    $env:RUSTUP_HOME = Join-Path $project 'tools\rustup'
    # This entry point builds Release only. Rust LTO is in Cargo.toml; the
    # native C shim and bundled SQLite use separate MSVC whole-program LTCG.
    $env:RUSTFLAGS = '-C target-feature=+crt-static -C link-arg=/LTCG'
    $env:CFLAGS_x86_64_pc_windows_msvc = ($env:CFLAGS_x86_64_pc_windows_msvc + ' /GL').Trim()
    $env:PATH = (Join-Path $project 'daemon\vendor\ffmpeg\bin') + ';' + $env:PATH
    if ($Test) {
        & $cargo test --locked --release --manifest-path $manifest
    } else {
        & $cargo build --locked --release --manifest-path $manifest
    }
    if ($LASTEXITCODE -ne 0) { throw 'NTPods daemon build/test failed.' }
    if (-not $Test) { Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $project 'daemon\target\release\ntpodsd.exe') }
} finally {
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
}
