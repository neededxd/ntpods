[CmdletBinding()]
param([ValidateRange(1,64)][int]$Jobs=8)
$ErrorActionPreference='Stop'
$project=Split-Path -Parent $PSScriptRoot
$source=Join-Path $project 'if820\host'
$build=Join-Path $project 'build\host'
$output=Join-Path $project 'dist'
& cmake.exe -S $source -B $build -G 'Visual Studio 17 2022' -A x64 "-DNTPODS_HOST_OUTPUT_DIRECTORY=$output" "-DCODECS_ROOT=$(Join-Path $project 'third-party')"
if ($LASTEXITCODE -ne 0) { throw 'Host configuration failed.' }
& cmake.exe --build $build --config Release --parallel $Jobs
if ($LASTEXITCODE -ne 0) { throw 'Host build failed.' }
& (Join-Path $output 'NTPods-IF820.exe') --self-test
if ($LASTEXITCODE -ne 0) { throw 'Host self-test failed.' }
& (Join-Path $project 'if820\tests\run-playback-clock-tests.cmd')
if ($LASTEXITCODE -ne 0) { throw 'Playback clock simulation failed.' }
& (Join-Path $project 'if820\tests\run-playback-recovery-tests.cmd')
if ($LASTEXITCODE -ne 0) { throw 'Automatic playback recovery tests failed.' }
& (Join-Path $project 'if820\tests\run-host-shutdown-tests.cmd') (Join-Path $build 'Release\btstack.lib')
if ($LASTEXITCODE -ne 0) { throw 'Graceful Bluetooth shutdown tests failed.' }
Get-FileHash -LiteralPath (Join-Path $output 'NTPods-IF820.exe') -Algorithm SHA256
