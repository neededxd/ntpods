[CmdletBinding()]
param([string]$Python = 'python')
$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path -Parent $PSScriptRoot
$venv = Join-Path $projectRoot 'tools\ezurio\venv'
if (-not (Test-Path -LiteralPath (Join-Path $venv 'Scripts\python.exe'))) {
    & $Python -m venv $venv
    if ($LASTEXITCODE -ne 0) { throw 'Failed to create Python environment.' }
}
& (Join-Path $venv 'Scripts\python.exe') -m pip install 'pyocd==0.42.0' 'pyserial==3.5' 'intelhex==2.3.0'
if ($LASTEXITCODE -ne 0) { throw 'Failed to install dongle dependencies.' }
