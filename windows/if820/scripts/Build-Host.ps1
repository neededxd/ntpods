[CmdletBinding()]
param([ValidateRange(1,64)][int]$Jobs = 8)
$ErrorActionPreference = 'Stop'
& (Join-Path $PSScriptRoot 'Setup-HostDependencies.ps1')
$project = Split-Path -Parent $PSScriptRoot
$cmake = (Get-Command cmake.exe -ErrorAction Stop).Source
$source = Join-Path $project 'host'
$build = Join-Path $project 'build\host'
& $cmake -S $source -B $build -G 'Visual Studio 17 2022' -A x64
if ($LASTEXITCODE -ne 0) { throw 'Windows companion configuration failed. Visual Studio 2022 C++ Build Tools are required.' }
& $cmake --build $build --config Release --parallel $Jobs
if ($LASTEXITCODE -ne 0) { throw 'Windows companion build failed.' }
$executable = Join-Path $project 'dist\NTPods-IF820.exe'
& $executable --self-test
if ($LASTEXITCODE -ne 0) { throw 'Windows companion self-test failed.' }
& (Join-Path $project 'tests\run-playback-recovery-tests.cmd')
if ($LASTEXITCODE -ne 0) { throw 'Automatic playback recovery tests failed.' }
& (Join-Path $project 'tests\run-host-shutdown-tests.cmd') (Join-Path $build 'Release\btstack.lib')
if ($LASTEXITCODE -ne 0) { throw 'Graceful Bluetooth shutdown tests failed.' }
Get-FileHash -Algorithm SHA256 -LiteralPath $executable
