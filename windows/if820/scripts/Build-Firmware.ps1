[CmdletBinding()]
param([ValidateRange(1,64)][int]$Jobs = 8, [string]$PicoProject)
$ErrorActionPreference = 'Stop'
$project = Split-Path -Parent $PSScriptRoot
if (-not $PicoProject) { $PicoProject = Join-Path (Split-Path -Parent $project) 'pico2w' }
$sdk = Join-Path $picoProject 'deps/pico-sdk'
$arm = Join-Path $picoProject 'tools/arm'
$picotool = Join-Path $picoProject 'tools/picotool/picotool'
$pioasm = Join-Path $picoProject 'tools/pico-sdk-tools/pioasm'
$ninja = (Get-Command ninja.exe -ErrorAction Stop).Source
$python = (Get-Command python.exe -ErrorAction Stop).Source
$build = Join-Path $project 'build-firmware'
$savedPath = $env:PATH
try {
    $env:PATH = (Join-Path $arm 'bin') + ';' + $savedPath
    & cmake -S (Join-Path $project 'firmware') -B $build -G Ninja '-DCMAKE_BUILD_TYPE=Release' `
        '-DCMAKE_POLICY_VERSION_MINIMUM=3.5' '-DPICO_BOARD=pico' "-DPICO_SDK_PATH=$sdk" `
        "-DPICO_TOOLCHAIN_PATH=$arm" "-Dpicotool_DIR=$picotool" "-Dpioasm_DIR=$pioasm" `
        "-DCMAKE_MAKE_PROGRAM=$ninja" "-DPython3_EXECUTABLE=$python"
    if ($LASTEXITCODE -ne 0) { throw 'Firmware configure failed.' }
    & cmake --build $build --parallel $Jobs
    if ($LASTEXITCODE -ne 0) { throw 'Firmware build failed.' }
    & (Join-Path $picotool 'picotool.exe') info -a (Join-Path $build 'ntpods_if820_bridge.uf2')
    if ($LASTEXITCODE -ne 0) { throw 'UF2 validation failed.' }
    $null = New-Item -ItemType Directory -Path (Join-Path $project 'dist') -Force
    foreach ($extension in @('uf2','elf')) {
        Copy-Item -LiteralPath (Join-Path $build "ntpods_if820_bridge.$extension") -Destination (Join-Path $project "dist/NTPods-IF820-Bridge.$extension") -Force
    }
    & (Join-Path $arm 'bin/arm-none-eabi-size.exe') (Join-Path $build 'ntpods_if820_bridge.elf')
    Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $project 'dist/NTPods-IF820-Bridge.uf2')
} finally { $env:PATH = $savedPath }
