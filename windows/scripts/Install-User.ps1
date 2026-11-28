# Install the staged user-mode app without invoking the original driver installer.
[CmdletBinding()]
param([switch]$ValidateOnly)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$project = Split-Path $PSScriptRoot -Parent
$source = [IO.Path]::GetFullPath((Join-Path $project 'dist'))
$destination = [IO.Path]::GetFullPath((Join-Path $env:LOCALAPPDATA 'NTPods'))
$manifest = Get-Content -LiteralPath (Join-Path $source 'app-manifest.json') -Raw | ConvertFrom-Json
$payloadNames = @('winui','licenses','ntpodsd.exe','NTPods-IF820.exe','avcodec-61.dll','avutil-59.dll','swresample-5.dll','START-NTPods.cmd','START-HERE.txt','app-manifest.json','SHA256SUMS.txt')

function Get-ChildPath([string]$Root, [string]$Relative) {
    $base = [IO.Path]::GetFullPath($Root).TrimEnd('\') + '\'
    $full = [IO.Path]::GetFullPath((Join-Path $base $Relative))
    if (-not $full.StartsWith($base, [StringComparison]::OrdinalIgnoreCase)) { throw "Path escapes install directory: $Relative" }
    return $full
}
function Assert-Payload([string]$Root) {
    foreach ($entry in $manifest.files) {
        $path = Get-ChildPath $Root $entry.path
        if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { throw "Missing payload: $($entry.path)" }
        if ((Get-Item -LiteralPath $path).Length -ne $entry.bytes -or
            (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -ne $entry.sha256) { throw "Payload hash mismatch: $($entry.path)" }
    }
}
function Get-AppProcesses {
    @(Get-CimInstance Win32_Process | Where-Object { $_.Name -in @('ntpods-winui.exe','ntpodsd.exe','NTPods-IF820.exe') })
}
function Stop-MainApp {
    $processes = Get-AppProcesses
    foreach ($process in $processes | Where-Object { $_.Name -ne 'NTPods-IF820.exe' }) {
        $allowed = @((Join-Path $source 'winui\ntpods-winui.exe'),(Join-Path $source 'ntpodsd.exe'),
            (Join-Path $destination 'winui\ntpods-winui.exe'),(Join-Path $destination 'ntpodsd.exe'))
        if ($process.ExecutablePath -notin $allowed) { throw "Unexpected running NTPods path; leaving it untouched: $($process.ExecutablePath)" }
    }
    foreach ($process in $processes | Where-Object Name -eq 'ntpods-winui.exe') {
        Stop-Process -Id $process.ProcessId -ErrorAction Stop
    }
    $daemons = @($processes | Where-Object Name -eq 'ntpodsd.exe')
    if ($daemons.Count -gt 1) { throw 'More than one NTPods daemon is running.' }
    if ($daemons.Count -eq 1) {
        $pipe = [IO.Pipes.NamedPipeClientStream]::new('.', 'NTPods-cmds', [IO.Pipes.PipeDirection]::Out)
        $writer = $null
        try {
            $pipe.Connect(5000)
            $writer = [IO.StreamWriter]::new($pipe, [Text.UTF8Encoding]::new($false))
            $writer.AutoFlush = $true
            $writer.WriteLine('{"cmd":"shutdown"}')
        } finally { if ($writer) { $writer.Dispose() }; $pipe.Dispose() }
        $waitFor = @($daemons[0].ProcessId) + @($processes | Where-Object ParentProcessId -eq $daemons[0].ProcessId | ForEach-Object ProcessId)
        $deadline = [DateTime]::UtcNow.AddSeconds(15)
        while (@(Get-Process -Id $waitFor -ErrorAction SilentlyContinue).Count -gt 0) {
            if ([DateTime]::UtcNow -ge $deadline) { throw 'NTPods did not finish its graceful shutdown; install cancelled.' }
            Start-Sleep -Milliseconds 200
        }
    }
}

Assert-Payload $source
foreach ($name in $payloadNames) {
    if (-not (Test-Path -LiteralPath (Get-ChildPath $source $name))) { throw "Missing install item: $name" }
}
if ($ValidateOnly) {
    [pscustomobject]@{validatedFiles=@($manifest.files).Count;source=$source;destination=$destination} | ConvertTo-Json
    return
}

$null = New-Item -ItemType Directory -Path $destination -Force
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$backup = Get-ChildPath $destination ('backups\' + $stamp + '-' + [Guid]::NewGuid().ToString('N').Substring(0,8))
$oldApp = Get-ChildPath $backup 'app'
$stage = Get-ChildPath $destination ('.stage-' + [Guid]::NewGuid().ToString('N'))
$null = New-Item -ItemType Directory -Path $oldApp, $stage, (Get-ChildPath $backup 'user-data'), (Get-ChildPath $backup 'shortcuts') -Force
foreach ($name in $payloadNames) { Copy-Item -LiteralPath (Get-ChildPath $source $name) -Destination (Get-ChildPath $stage $name) -Recurse }
Assert-Payload $stage

$runPath = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$runValues = @{}
if (Test-Path $runPath) {
    $run = Get-ItemProperty $runPath
    foreach ($name in @('NTPods','NTPods Daemon')) {
        $property = $run.PSObject.Properties[$name]
        if ($null -ne $property) { $runValues[$name] = [string]$property.Value }
    }
}
$shell = New-Object -ComObject WScript.Shell
$shortcuts = @()
$startLink = Join-Path ([Environment]::GetFolderPath('Programs')) 'NTPods.lnk'
$startupRoot = [Environment]::GetFolderPath('Startup').TrimEnd('\') + '\'
foreach ($root in @([Environment]::GetFolderPath('Desktop'),[Environment]::GetFolderPath('StartMenu'))) {
    foreach ($file in @(Get-ChildItem -LiteralPath $root -Filter '*NTPods*.lnk' -Recurse -ErrorAction SilentlyContinue)) {
        $shortcut = $shell.CreateShortcut($file.FullName)
        if ([IO.Path]::GetFileName($shortcut.TargetPath) -ne 'ntpods-winui.exe' -and $file.FullName -ne $startLink) { continue }
        $copyName = 'shortcut-' + $shortcuts.Count + '.lnk'
        Copy-Item -LiteralPath $file.FullName -Destination (Get-ChildPath $backup ('shortcuts\' + $copyName))
        $shortcuts += [pscustomobject]@{path=$file.FullName;backup=$copyName;arguments=$shortcut.Arguments}
    }
}
$state = [ordered]@{createdUtc=[DateTime]::UtcNow.ToString('o');destination=$destination;source=$source;runValues=$runValues;shortcuts=$shortcuts;startMenuShortcut=$startLink;manifestFiles=@($manifest.files).Count}
$state | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Get-ChildPath $backup 'install-state.json') -Encoding UTF8

# Presence of this signal keeps the standalone panel from reclaiming serial ports
# while the installed app replaces the running workspace app.
$lease = [Threading.Mutex]::new($false, 'Local\NTPodsIF820.Integrated')
$movedOld = [Collections.Generic.List[string]]::new()
$movedNew = [Collections.Generic.List[string]]::new()
try {
    Stop-MainApp
    foreach ($name in @('winui-settings.json','if820-mic-gain.json','heart-rate.sqlite3','heart-rate.sqlite3-wal','heart-rate.sqlite3-shm')) {
        $path = Get-ChildPath $destination $name
        if (Test-Path -LiteralPath $path) { Copy-Item -LiteralPath $path -Destination (Get-ChildPath $backup ('user-data\' + $name)) }
    }
    try {
        foreach ($name in $payloadNames) {
            $oldPath = Get-ChildPath $destination $name
            if (Test-Path -LiteralPath $oldPath) {
                Move-Item -LiteralPath $oldPath -Destination (Get-ChildPath $oldApp $name)
                $movedOld.Add($name)
            }
            Move-Item -LiteralPath (Get-ChildPath $stage $name) -Destination $oldPath
            $movedNew.Add($name)
        }
        Assert-Payload $destination
    } catch {
        foreach ($name in $movedNew) { Move-Item -LiteralPath (Get-ChildPath $destination $name) -Destination (Get-ChildPath $stage $name) }
        foreach ($name in $movedOld) { Move-Item -LiteralPath (Get-ChildPath $oldApp $name) -Destination (Get-ChildPath $destination $name) }
        throw
    }

    $installedExe = Get-ChildPath $destination 'winui\ntpods-winui.exe'
    foreach ($path in @($shortcuts | ForEach-Object path) + @($startLink) | Select-Object -Unique) {
        $shortcut = $shell.CreateShortcut($path)
        $shortcut.TargetPath = $installedExe
        $shortcut.Arguments = if ($path.StartsWith($startupRoot, [StringComparison]::OrdinalIgnoreCase)) { '--tray' } else { '--show' }
        $shortcut.WorkingDirectory = Split-Path $installedExe -Parent
        $shortcut.Description = 'NTPods with IF820 USB dongle support'
        $shortcut.IconLocation = $installedExe + ',0'
        $shortcut.Save()
    }
    if ($runValues.Count -gt 0) {
        if (-not (Test-Path $runPath)) { $null = New-Item -Path $runPath -Force }
        Set-ItemProperty -Path $runPath -Name 'NTPods' -Value ('"' + $installedExe + '" --tray')
        Remove-ItemProperty -Path $runPath -Name 'NTPods Daemon' -ErrorAction SilentlyContinue
    }
    Remove-Item -LiteralPath $stage # Empty after all payload items have moved.
    $launched = Start-Process -FilePath $installedExe -ArgumentList '--show' -WorkingDirectory (Split-Path $installedExe -Parent) -PassThru
    $deadline = [DateTime]::UtcNow.AddSeconds(20)
    do {
        Start-Sleep -Milliseconds 300
        $installedDaemon = @(Get-AppProcesses | Where-Object { $_.Name -eq 'ntpodsd.exe' -and $_.ExecutablePath -eq (Join-Path $destination 'ntpodsd.exe') })
    } while ($installedDaemon.Count -eq 0 -and [DateTime]::UtcNow -lt $deadline -and -not $launched.HasExited)
    if ($installedDaemon.Count -eq 0) { throw "Files installed, but installed daemon did not start. Backup: $backup" }
    $readyPipe = [IO.Pipes.NamedPipeClientStream]::new('.', 'NTPods-cmds', [IO.Pipes.PipeDirection]::Out)
    try { $readyPipe.Connect(10000) } finally { $readyPipe.Dispose() }
    $receipt = [ordered]@{installedUtc=[DateTime]::UtcNow.ToString('o');destination=$destination;backup=$backup;verifiedFiles=@($manifest.files).Count;appProcessId=$launched.Id;daemonProcessId=$installedDaemon[0].ProcessId;startupEnabled=($runValues.Count -gt 0);standalonePreserved=$true}
    $receipt | ConvertTo-Json | Set-Content -LiteralPath (Get-ChildPath $destination 'installation-receipt.json') -Encoding UTF8
    $receipt | ConvertTo-Json
} finally { $lease.Dispose() }
