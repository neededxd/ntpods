[CmdletBinding()]
param(
    [string]$Python = 'python',
    [switch]$SkipInstall
)
$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path -Parent $PSScriptRoot
$environmentPath = Join-Path $projectRoot 'tools\setup-builder'
$interpreter = Join-Path $environmentPath 'Scripts\python.exe'
if (-not (Test-Path -LiteralPath $interpreter -PathType Leaf)) {
    if ($SkipInstall) { throw 'The project-local setup builder is missing. Run without -SkipInstall first.' }
    & $Python -m venv $environmentPath
    if ($LASTEXITCODE -ne 0) { throw 'Could not create the project-local setup builder environment.' }
}
if (-not $SkipInstall) {
    & $interpreter -m pip install --disable-pip-version-check -r (Join-Path $PSScriptRoot 'setup-helper-requirements.txt')
    if ($LASTEXITCODE -ne 0) { throw 'Could not install pinned setup-builder requirements.' }
}
$destination = Join-Path $projectRoot 'dist\setup-helper'
$work = Join-Path $projectRoot 'build-setup-helper'
New-Item -ItemType Directory -Path $destination,$work -Force | Out-Null
& $interpreter -m unittest discover -s (Join-Path $projectRoot 'tests') -p 'test_dongle_setup.py' -v
if ($LASTEXITCODE -ne 0) { throw 'Setup helper tests failed.' }
& $interpreter -m PyInstaller --noconfirm --clean --onefile --console --name NTPods-DongleSetup `
    --distpath $destination --workpath (Join-Path $work 'work') --specpath $work `
    --collect-all pyocd --collect-all cmsis_pack_manager --collect-all libusb_package `
    --collect-all usb --hidden-import serial.tools.list_ports_windows `
    (Join-Path $PSScriptRoot 'dongle_setup.py')
if ($LASTEXITCODE -ne 0) { throw 'Could not freeze the setup helper.' }
& $interpreter (Join-Path $PSScriptRoot 'collect_setup_licenses.py') (Join-Path $destination 'licenses\setup-helper')
if ($LASTEXITCODE -ne 0) { throw 'Could not collect setup dependency notices.' }
& (Join-Path $destination 'NTPods-DongleSetup.exe') self-test
if ($LASTEXITCODE -ne 0) { throw 'Frozen setup dependency smoke test failed.' }
Get-FileHash -LiteralPath (Join-Path $destination 'NTPods-DongleSetup.exe') -Algorithm SHA256
