[CmdletBinding()]
param([switch]$NoRestore, [switch]$Stage)
$ErrorActionPreference = 'Stop'
$project = Split-Path -Parent $PSScriptRoot
$env:NUGET_PACKAGES = Join-Path $project 'tools\nuget-packages'
$env:DOTNET_CLI_HOME = Join-Path $project 'tools\dotnet-home'
$env:DOTNET_SKIP_FIRST_TIME_EXPERIENCE = '1'
$env:DOTNET_CLI_TELEMETRY_OPTOUT = '1'
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path -LiteralPath $vswhere)) { throw 'Visual Studio MSBuild is required for WinUI PRI resources.' }
$msbuild = & $vswhere -latest -products '*' -requires Microsoft.Component.MSBuild -find 'MSBuild\**\Bin\MSBuild.exe' | Select-Object -First 1
if (-not $msbuild) { throw 'Visual Studio MSBuild was not found.' }
$csproj = Join-Path $project 'winui\NTPods.WinUI\NTPods.WinUI.csproj'
if (-not $NoRestore) {
    & $msbuild $csproj -t:Restore -p:Configuration=Release -p:Platform=x64 -nologo -verbosity:minimal
    if ($LASTEXITCODE -ne 0) { throw 'WinUI package restore failed.' }
}
& $msbuild $csproj -t:Build -p:Configuration=Release -p:Platform=x64 -p:RestorePackages=false -nologo -verbosity:minimal
if ($LASTEXITCODE -ne 0) { throw 'WinUI build failed.' }
if ($Stage) {
    $output = Join-Path $project 'winui\NTPods.WinUI\bin\x64\Release\net10.0-windows10.0.19041.0\win-x64'
    if (-not (Test-Path -LiteralPath (Join-Path $output 'ntpods-winui.exe'))) { throw 'WinUI output executable is missing.' }
    $destination = Join-Path $project 'dist\winui'
    [void](New-Item -ItemType Directory -Force -Path $destination)
    Get-ChildItem -LiteralPath $output -Force | Copy-Item -Destination $destination -Recurse -Force
    Get-FileHash -LiteralPath (Join-Path $destination 'ntpods-winui.dll') -Algorithm SHA256
}
