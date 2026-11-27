[CmdletBinding()]
param([ValidateRange(1,64)][int]$Jobs = 8, [Alias('PicoProject')][string]$ToolchainRoot)
$ErrorActionPreference = 'Stop'
$project = Split-Path -Parent $PSScriptRoot
if (-not $ToolchainRoot) { $ToolchainRoot = Join-Path (Split-Path -Parent $project) 'toolchains/pico' }
$sdk = Join-Path $ToolchainRoot 'deps/pico-sdk'
$arm = Join-Path $ToolchainRoot 'tools/arm'
$picotool = Join-Path $ToolchainRoot 'tools/picotool/picotool'
$pioasm = Join-Path $ToolchainRoot 'tools/pico-sdk-tools/pioasm'
$ninja = (Get-Command ninja.exe -ErrorAction Stop).Source
$python = (Get-Command python.exe -ErrorAction Stop).Source
$build = Join-Path $project 'build-backup'
$savedPath = $env:PATH
try {
    $env:PATH = (Join-Path $arm 'bin') + ';' + $savedPath
    & cmake -S (Join-Path $project 'firmware-backup') -B $build -G Ninja '-DCMAKE_BUILD_TYPE=Release' `
        '-DCMAKE_POLICY_VERSION_MINIMUM=3.5' '-DPICO_BOARD=pico' "-DPICO_SDK_PATH=$sdk" `
        "-DPICO_TOOLCHAIN_PATH=$arm" "-Dpicotool_DIR=$picotool" "-Dpioasm_DIR=$pioasm" `
        "-DCMAKE_MAKE_PROGRAM=$ninja" "-DPython3_EXECUTABLE=$python"
    if ($LASTEXITCODE -ne 0) { throw 'RAM backup firmware configure failed.' }
    & cmake --build $build --parallel $Jobs
    if ($LASTEXITCODE -ne 0) { throw 'RAM backup firmware build failed.' }
    New-Item -ItemType Directory -Force -Path (Join-Path $project 'dist') | Out-Null
    foreach ($extension in @('uf2','elf')) {
        Copy-Item -LiteralPath (Join-Path $build "ntpods_if820_ram_backup.$extension") -Destination (Join-Path $project "dist/IF820-RAM-Backup.$extension") -Force
    }
    & (Join-Path $arm 'bin/arm-none-eabi-size.exe') (Join-Path $build 'ntpods_if820_ram_backup.elf')
    Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $project 'dist/IF820-RAM-Backup.uf2')
} finally { $env:PATH = $savedPath }
