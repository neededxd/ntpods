[CmdletBinding()]
param(
    [ValidateRange(1,64)][int]$Jobs = 8,
    [switch]$SkipSetup,
    [string]$ToolchainRoot
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$projectDir = Split-Path -Parent $PSScriptRoot
$windowsDir = Split-Path -Parent (Split-Path -Parent $projectDir)
$sharedToolchainDir = Join-Path $windowsDir 'toolchains\pico'
if (-not $ToolchainRoot) { $ToolchainRoot = $sharedToolchainDir }
$toolchainLockPath = Join-Path $sharedToolchainDir 'dependencies.lock.json'
$codecsDir = Join-Path $windowsDir 'third-party'
$lockPath = Join-Path $projectDir 'dependencies.lock.json'
$lock = Get-Content -LiteralPath $lockPath -Raw | ConvertFrom-Json
if ($lock.firmware.commit -notmatch '^[0-9a-f]{40}$') { throw 'Invalid pinned firmware base commit.' }
if (-not $SkipSetup) { & (Join-Path $PSScriptRoot 'Setup-Build.ps1') -ToolchainRoot $ToolchainRoot }
$cmake = (Get-Command cmake.exe -ErrorAction Stop).Source
$ninja = (Get-Command ninja.exe -ErrorAction Stop).Source
$python = (Get-Command python.exe -ErrorAction Stop).Source
$firmwareDir = Join-Path $projectDir 'firmware'
$buildDir = Join-Path $projectDir 'build\firmware'
$distDir = Join-Path $projectDir 'dist'
$sdkDir = Join-Path $ToolchainRoot 'deps/pico-sdk'
$armDir = Join-Path $ToolchainRoot 'tools/arm'
$picotoolDir = Join-Path $ToolchainRoot 'tools/picotool/picotool'
$pioasmDir = Join-Path $ToolchainRoot 'tools/pico-sdk-tools/pioasm'
$savedPath = $env:PATH
try {
    $env:PATH = (Join-Path $armDir 'bin') + ';' + $savedPath
    & $cmake -S $firmwareDir -B $buildDir -G Ninja '-DCMAKE_BUILD_TYPE=Release' `
        '-DCMAKE_POLICY_VERSION_MINIMUM=3.5' '-DPICO_BOARD=pico2_w' `
        "-DPICO_SDK_PATH=$sdkDir" "-DPICO_TOOLCHAIN_PATH=$armDir" `
        "-Dpicotool_DIR=$picotoolDir" "-Dpioasm_DIR=$pioasmDir" `
        "-DCMAKE_MAKE_PROGRAM=$ninja" "-DPython3_EXECUTABLE=$python" "-DCODECS_ROOT=$codecsDir"
    if ($LASTEXITCODE -ne 0) { throw 'CMake configuration failed.' }
    & $cmake --build $buildDir --parallel $Jobs
    if ($LASTEXITCODE -ne 0) { throw 'Firmware compilation failed; dist was not updated.' }
    $uf2 = Join-Path $buildDir 'PicoW_USB_BT_Audio.uf2'
    if (-not (Test-Path -LiteralPath $uf2 -PathType Leaf)) { throw "Build did not produce $uf2" }
    & (Join-Path $picotoolDir 'picotool.exe') info -a $uf2
    if ($LASTEXITCODE -ne 0) { throw 'picotool could not validate the generated firmware.' }
    New-Item -ItemType Directory -Path $distDir -Force | Out-Null
    $output = Join-Path $distDir 'NTPods-Pico2W.uf2'
    Copy-Item -LiteralPath $uf2 -Destination $output -Force
    Copy-Item -LiteralPath (Join-Path $buildDir 'PicoW_USB_BT_Audio.elf') -Destination (Join-Path $distDir 'NTPods-Pico2W.elf') -Force
    $hash = (Get-FileHash -LiteralPath $output -Algorithm SHA256).Hash.ToLowerInvariant()
    # The firmware is vendored in NTPods. Its enclosing Git HEAD identifies the
    # fork, not the original USBPods base; keep both provenance fields distinct.
    $sourceHash = $lock.firmware.commit
    $forkDir = Split-Path -Parent $windowsDir
    $forkRevision = $null
    if (Test-Path -LiteralPath (Join-Path $forkDir '.git')) {
        $forkRevision = (& git -c "safe.directory=$($forkDir.Replace('\','/'))" -C $forkDir rev-parse HEAD).Trim()
        if ($LASTEXITCODE -ne 0) { throw 'Could not record fork revision.' }
    }
    # Identify firmware plus the shared codecs independently of their upstream
    # revision. Logical path prefixes keep the digest independent of checkout path.
    $sourceFiles = foreach ($tree in @(
        @{ Root = $firmwareDir; Prefix = 'firmware/' },
        @{ Root = (Join-Path $codecsDir 'fdk-aac'); Prefix = 'third-party/fdk-aac/' },
        @{ Root = (Join-Path $codecsDir 'ldacBT'); Prefix = 'third-party/ldacBT/' }
    )) {
        Get-ChildItem -LiteralPath $tree.Root -Recurse -File -Force |
            Where-Object { $_.FullName -notmatch '[\\/]\.git[\\/]' } |
            ForEach-Object {
                [PSCustomObject]@{
                    Path = $tree.Prefix + $_.FullName.Substring($tree.Root.Length + 1).Replace('\','/')
                    Hash = (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
                }
            }
    }
    $sourceRecords = @($sourceFiles | Sort-Object Path | ForEach-Object { $_.Path + [char]0 + $_.Hash }) -join "`n"
    $sha = [Security.Cryptography.SHA256]::Create()
    try {
        $sourceTreeHash = [BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($sourceRecords))).Replace('-','').ToLowerInvariant()
    } finally { $sha.Dispose() }
    $manifest = [ordered]@{
        schemaVersion = 1
        board = 'pico2_w'
        firmware = [ordered]@{
            file = 'NTPods-Pico2W.uf2'
            sha256 = $hash
            source = 'firmware/ and ../../third-party/ codecs (USBPods v1.0.0 with local NTPods changes)'
            version = 'ntpods-pico2w-0.1.0'
        }
        builtAtUtc = [DateTime]::UtcNow.ToString('o')
        sourceBaseCommit = $sourceHash
        forkRevision = $forkRevision
        sourceTreeSha256 = $sourceTreeHash
        sourceTreeHashFormat = 'SHA256 of UTF-8 LF-joined records sorted by relative path: path + NUL + lowercase file SHA256; excludes .git; no trailing LF'
        dependencyLockSha256 = (Get-FileHash -LiteralPath $lockPath -Algorithm SHA256).Hash.ToLowerInvariant()
        toolchainLockSha256 = (Get-FileHash -LiteralPath $toolchainLockPath -Algorithm SHA256).Hash.ToLowerInvariant()
        validation = 'Compiled for pico2_w; parsed by picotool. Hardware validation still required.'
    }
    $manifest | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $distDir 'firmware-manifest.json') -Encoding UTF8
    "$hash  NTPods-Pico2W.uf2" | Set-Content -LiteralPath (Join-Path $distDir 'SHA256SUMS.txt') -Encoding ASCII
    Write-Host "Ready: $output"
} finally { $env:PATH = $savedPath }
