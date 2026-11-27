# Downloads the shared, pinned RP2040/RP2350 Windows build environment. No administrator
# rights, global PATH edits, driver installation, or board access is required.
[CmdletBinding()]
param([string]$ToolchainRoot)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
if (-not $ToolchainRoot) { $ToolchainRoot = $PSScriptRoot }
$projectDir = [IO.Path]::GetFullPath($ToolchainRoot)
$lock = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'dependencies.lock.json') -Raw | ConvertFrom-Json
$toolsDir = Join-Path $projectDir 'tools'
$sdkDir = Join-Path $projectDir 'deps/pico-sdk'
$git = (Get-Command git.exe -ErrorAction Stop).Source
foreach ($name in 'cmake.exe', 'ninja.exe', 'python.exe') {
    if (-not (Get-Command $name -ErrorAction SilentlyContinue)) {
        throw "Install $name and add it to PATH before building. Flashing the supplied UF2 does not need build tools."
    }
}

function Invoke-CheckedGit([string[]]$GitArguments) {
    & $git @GitArguments
    if ($LASTEXITCODE -ne 0) { throw "Git failed (exit $LASTEXITCODE): $($GitArguments -join ' ')" }
}
function Git-Options([string]$Directory) {
    return @('-c', ('safe.directory=' + $Directory.Replace('\','/')), '-C', $Directory)
}

New-Item -ItemType Directory -Path $toolsDir,(Join-Path $projectDir 'deps') -Force | Out-Null
Add-Type -AssemblyName System.IO.Compression.FileSystem
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
foreach ($archive in $lock.archives) {
    $destination = Join-Path $toolsDir $archive.directory
    $executable = Join-Path $destination $archive.executable
    if (Test-Path -LiteralPath $executable -PathType Leaf) { continue }
    if (Test-Path -LiteralPath $destination) {
        throw "Incomplete tool directory: $destination. Rename it before retrying; setup will not overwrite an existing tool directory."
    }
    $zipPath = Join-Path $toolsDir $archive.name
    if (-not (Test-Path -LiteralPath $zipPath -PathType Leaf)) {
        Write-Host "Downloading $($archive.name) ($($archive.version))..."
        $partial = $zipPath + '.download'
        Invoke-WebRequest -UseBasicParsing -Uri $archive.url -OutFile $partial
        $downloadHash = (Get-FileHash -LiteralPath $partial -Algorithm SHA256).Hash
        if ($downloadHash -ine $archive.sha256) { throw "Checksum mismatch for $($archive.name). The download has not been extracted." }
        Move-Item -LiteralPath $partial -Destination $zipPath -Force
    }
    if ((Get-FileHash -LiteralPath $zipPath -Algorithm SHA256).Hash -ine $archive.sha256) {
        throw "Checksum mismatch for $zipPath. Remove that archive and retry."
    }
    Write-Host "Extracting $($archive.name)..."
    [IO.Compression.ZipFile]::ExtractToDirectory($zipPath, $destination)
    if (-not (Test-Path -LiteralPath $executable -PathType Leaf)) { throw "Expected tool missing: $executable" }
}

if (-not (Test-Path -LiteralPath (Join-Path $sdkDir '.git'))) {
    if (Test-Path -LiteralPath $sdkDir) { throw "SDK directory exists without Git metadata: $sdkDir" }
    Invoke-CheckedGit -GitArguments @('clone', '--depth', '1', '--branch', $lock.sdk.ref, $lock.sdk.url, $sdkDir)
}
$sdkGit = Git-Options $sdkDir
$sdkCommit = (& $git @sdkGit rev-parse HEAD).Trim()
if ($LASTEXITCODE -ne 0 -or $sdkCommit -ne $lock.sdk.commit) {
    throw "SDK must be pinned to $($lock.sdk.commit); found $sdkCommit. Setup will not reset an existing checkout."
}
$allGit = @('-c', ('safe.directory=' + $sdkDir.Replace('\','/')))
foreach ($submodule in $lock.sdk.submodules) {
    $allGit += @('-c', ('safe.directory=' + (Join-Path $sdkDir $submodule).Replace('\','/')))
}
$allGit += @('-C', $sdkDir)
Invoke-CheckedGit ($allGit + @('submodule', 'update', '--init', '--depth', '1', '--') + @($lock.sdk.submodules))

$tinyusbDir = Join-Path $sdkDir 'lib/tinyusb'
$tinyGit = Git-Options $tinyusbDir
$patch = Join-Path $PSScriptRoot 'patches/tinyusb-0.18-rp2350-panic-fix.patch'
if (-not (Test-Path -LiteralPath $patch)) { throw "Missing required USB stability patch: $patch" }
# An already-applied patch passes the reverse check; never apply it twice.
$savedErrorAction = $ErrorActionPreference
try {
    $ErrorActionPreference = 'Continue'
    & $git @tinyGit apply --reverse --check $patch 2>&1 | Out-Null
    $alreadyApplied = $LASTEXITCODE -eq 0
} finally { $ErrorActionPreference = $savedErrorAction }
if (-not $alreadyApplied) {
    Invoke-CheckedGit ($tinyGit + @('apply', '--check', $patch))
    Invoke-CheckedGit ($tinyGit + @('apply', $patch))
}
Write-Host 'Build dependencies ready: Pico SDK 2.1.1, GCC 14.2.Rel1, picotool/pioasm 2.1.1; TinyUSB patch applied.'
