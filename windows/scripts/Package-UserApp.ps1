# Package the complete user-mode app. This path never installs kernel drivers.
[CmdletBinding()]
param([string]$OutputPath)
$ErrorActionPreference='Stop'
$project=Split-Path -Parent $PSScriptRoot
& (Join-Path $PSScriptRoot 'Stage-App.ps1')
$dist=Join-Path $project 'dist'
if (-not $OutputPath) {$OutputPath=Join-Path $project 'build\NTPods-IF820-Windows-x64.zip'}
$OutputPath=[IO.Path]::GetFullPath($OutputPath)
[void](New-Item -ItemType Directory -Force -Path (Split-Path -Parent $OutputPath))
$manifest=Get-Content -LiteralPath (Join-Path $dist 'app-manifest.json') -Raw|ConvertFrom-Json
foreach($entry in $manifest.files) {
    if((Get-FileHash -LiteralPath (Join-Path $dist $entry.path) -Algorithm SHA256).Hash -ine $entry.sha256) {
        throw "Staged release file changed: $($entry.path)"
    }
}
Add-Type -AssemblyName System.IO.Compression.FileSystem
$temporary=$OutputPath+'.'+[Guid]::NewGuid().ToString('N')+'.tmp'
[IO.Compression.ZipFile]::CreateFromDirectory($dist,$temporary,[IO.Compression.CompressionLevel]::Optimal,$false)
Move-Item -LiteralPath $temporary -Destination $OutputPath -Force
Get-FileHash -LiteralPath $OutputPath -Algorithm SHA256
