# Archived Pico 2 W entry point; the pinned SDK/tools are shared with IF820.
[CmdletBinding()]
param([string]$ToolchainRoot)
$ErrorActionPreference = 'Stop'
$windowsDir = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $PSScriptRoot))
$shared = Join-Path $windowsDir 'toolchains\pico\Setup-Build.ps1'
& $shared -ToolchainRoot $ToolchainRoot
