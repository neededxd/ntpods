# Download only the pinned Bluetooth source. Does not access USB devices.
[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
$project = Split-Path -Parent $PSScriptRoot
$lock = Get-Content -LiteralPath (Join-Path $project 'dependencies.lock.json') -Raw | ConvertFrom-Json
$git = (Get-Command git.exe -ErrorAction Stop).Source
$checkout = [IO.Path]::GetFullPath((Join-Path $project 'deps\btstack'))
$gitArgs = @('-c', ('safe.directory=' + $checkout.Replace('\','/')), '-C', $checkout)
function Invoke-Git([string[]]$Arguments) {
    & $git @Arguments
    if ($LASTEXITCODE -ne 0) { throw 'Pinned BTstack dependency setup failed.' }
}
if (-not (Test-Path -LiteralPath $checkout)) {
    $null = New-Item -ItemType Directory -Path $checkout -Force
    Invoke-Git ($gitArgs + @('init'))
    Invoke-Git ($gitArgs + @('remote','add','origin',[string]$lock.btstack.url))
    Invoke-Git ($gitArgs + @('fetch','--depth','1','origin',[string]$lock.btstack.commit))
    Invoke-Git ($gitArgs + @('checkout','--detach',[string]$lock.btstack.commit))
}
if (-not (Test-Path -LiteralPath (Join-Path $checkout '.git'))) {
    throw "BTstack folder exists without Git metadata: $checkout. Existing files were not changed."
}
$revision = (& $git @gitArgs rev-parse HEAD).Trim()
if ($LASTEXITCODE -ne 0 -or $revision -ne $lock.btstack.commit) {
    throw "Expected BTstack $($lock.btstack.commit), found $revision. Existing checkout was not reset."
}
$changes = @(& $git @gitArgs status --porcelain)
if ($LASTEXITCODE -ne 0 -or $changes.Count -ne 0) {
    throw 'BTstack has local changes. Preserve them separately before preparing a clean pinned dependency.'
}
Write-Output "Verified BTstack $revision. Its license is in deps\btstack\LICENSE."
