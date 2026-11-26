# SPDX-License-Identifier: GPL-3.0-only
# Windows PowerShell 5.1 + inbox .NET/WinForms. This companion must remain running for audio.
[CmdletBinding()]
param([switch]$SelfTest, [switch]$UiSmokeTest, [string]$PreviewPath, [switch]$NoAutoStart, [switch]$StartMinimized)

Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'
$projectDir = Split-Path -Parent $PSScriptRoot
$hostPath = Join-Path $projectDir 'dist\NTPods-IF820.exe'

function New-NTPodsCommand {
    param([ValidateSet('status', 'anc', 'pair', 'reconnect', 'heart_rate')][string]$Command, [int]$Mode = 0, [bool]$Enabled = $false)
    $body = [ordered]@{ cmd = $Command }
    if ($Command -eq 'anc') {
        if ($Mode -lt 1 -or $Mode -gt 4) { throw 'Noise-control mode must be 1 through 4.' }
        $body.mode = $Mode
    }
    if ($Command -eq 'heart_rate') { $body.enabled = $Enabled }
    return ($body | ConvertTo-Json -Compress)
}

function Read-NTPodsEvent {
    param([string]$Line)
    if (-not $Line.StartsWith('@NTPODS ') -or $Line.Length -gt 4096) { return $null }
    try { $message = $Line.Substring(8) | ConvertFrom-Json -ErrorAction Stop } catch { return $null }
    if ($null -eq $message -or $null -eq $message.PSObject.Properties['event']) { return $null }
    switch ($message.event) {
        'status' {
            if ($null -ne $message.PSObject.Properties['protocol'] -and $message.protocol -ne 1) { return $null }
            foreach ($field in @('connected', 'aacp', 'mic')) {
                if ($null -eq $message.PSObject.Properties[$field] -or $message.$field -isnot [bool]) { return $null }
            }
            foreach ($field in @('hci_ready', 'connecting', 'scanning', 'heart_rate_enabled')) {
                if ($null -ne $message.PSObject.Properties[$field] -and $message.$field -isnot [bool]) { return $null }
            }
            foreach ($field in @('heart_rate', 'heart_rate_confidence', 'heart_rate_age_ms')) {
                if ($null -eq $message.PSObject.Properties[$field]) { continue }
                $value = $message.$field
                if ($value -isnot [int] -and $value -isnot [long]) { return $null }
                if ($value -eq -1) { continue }
                if ($field -eq 'heart_rate' -and ($value -lt 30 -or $value -gt 220)) { return $null }
                if ($field -eq 'heart_rate_confidence' -and ($value -lt 128 -or $value -gt 255)) { return $null }
                if ($field -eq 'heart_rate_age_ms' -and $value -lt 0) { return $null }
            }
            if ($null -ne $message.PSObject.Properties['heart_rate_state'] -and $message.heart_rate_state -notin
                @('disabled', 'connecting', 'warming_up', 'streaming', 'unavailable', 'error')) { return $null }
            foreach ($field in @('anc', 'left', 'right', 'case')) {
                if ($null -eq $message.PSObject.Properties[$field]) { return $null }
                $value = $message.$field
                if ($value -isnot [int] -and $value -isnot [long]) { return $null }
                if ($field -eq 'anc') {
                    if ($value -lt 0 -or $value -gt 4) { return $null }
                } elseif ($value -lt -1 -or $value -gt 100) { return $null }
            }
            return $message
        }
        'ack' {
            if ($null -eq $message.PSObject.Properties['cmd'] -or
                $message.cmd -notin @('status', 'anc', 'pair', 'reconnect', 'heart_rate') -or
                $null -eq $message.PSObject.Properties['ok'] -or $message.ok -isnot [bool]) { return $null }
            if ($null -ne $message.PSObject.Properties['error'] -and $message.error -isnot [string]) { return $null }
            return $message
        }
        'error' {
            if ($null -eq $message.PSObject.Properties['error'] -or $message.error -isnot [string] -or
                [string]::IsNullOrWhiteSpace($message.error)) { return $null }
            return $message
        }
        default { return $null }
    }
}

function Test-NTPodsControllerReady($State) {
    return ($null -ne $State -and $null -ne $State.PSObject.Properties['hci_ready'] -and $State.hci_ready -eq $true)
}

function Get-NTPodsPeerActivity([string]$Line) {
    # These messages come from the bundled host. They are hints about a pending
    # attempt only; connection success is always taken from structured status.
    if ($Line -match '^\[A2DP\] connect peer=[0-9A-F:]+ cid=0x[0-9A-F]+ status=0x([0-9A-F]{2})\b') {
        if ($Matches[1] -eq '00') { return 'connecting' }
        return 'failed'
    }
    if ($Line -match '^Bluetooth speaker detected, trying to connect to [0-9A-F:]+') { return 'connecting' }
    if ($Line -match '^(AVDTP source signaling|Streaming) connection failed: status [0-9]+') { return 'failed' }
    if ($Line -eq 'Start scanning...' -or $Line -eq 'No Bluetooth speakers found, scanning again...') { return 'scanning' }
    return $null
}

function Format-NTPodsBattery([int]$Level) {
    if ($Level -lt 0) { return '--' }
    return ('{0}%' -f $Level)
}

function Get-NTPodsHeartRateDisplay($State, [long]$ExtraAgeMs = 0) {
    $result = [PSCustomObject]@{ Supported = $false; Enabled = $false; Value = '-- BPM'; Detail = 'Waiting for companion' }
    if ($null -eq $State) { return $result }
    foreach ($field in @('heart_rate_enabled', 'heart_rate', 'heart_rate_confidence', 'heart_rate_age_ms', 'heart_rate_state')) {
        if ($null -eq $State.PSObject.Properties[$field]) { $result.Detail = 'Heart-rate support unavailable'; return $result }
    }
    $result.Supported = $true
    $result.Enabled = $State.heart_rate_enabled
    if (-not $State.heart_rate_enabled -or $State.heart_rate_state -eq 'disabled') { $result.Detail = 'Off'; return $result }
    if (-not $State.connected -or -not $State.aacp) { $result.Detail = 'Waiting for AirPods connection'; return $result }
    $result.Detail = switch ($State.heart_rate_state) {
        'connecting' { 'Connecting to sensor' }
        'warming_up' { 'Waiting for a stable reading' }
        'unavailable' { 'Heart-rate sensor unavailable' }
        'error' { 'Heart-rate request failed; try again' }
        'streaming' { 'Waiting for a recent reading' }
    }
    if ($State.heart_rate_state -eq 'streaming' -and $State.heart_rate -ge 30 -and $State.heart_rate -le 220 -and
        $State.heart_rate_confidence -ge 128 -and $State.heart_rate_age_ms -ge 0 -and
        ([double]$State.heart_rate_age_ms + [Math]::Max(0, $ExtraAgeMs)) -le 5000) {
        $result.Value = '{0} BPM' -f $State.heart_rate
        $result.Detail = 'Live reading'
    }
    return $result
}

function Get-NTPodsDonglePairs {
    param([object[]]$Devices)
    $groups = @{}
    foreach ($device in $Devices) {
        $id = [string]$device.PNPDeviceID
        $port = [string]$device.DeviceID
        # Both interfaces must belong to this exact custom firmware and same
        # composite parent. Never attach the audio bridge to an unrelated COM port.
        if ($port -notmatch '^COM[1-9][0-9]*$' -or
            $id -notmatch '^USB\\VID_CAFE&PID_4012&MI_(00|02)\\(.+)&[0-9A-F]{4}$') { continue }
        $role = if ($Matches[1] -eq '00') { 'HciPort' } else { 'AudioPort' }
        $parent = $Matches[2].ToUpperInvariant()
        if (-not $groups.ContainsKey($parent)) {
            $groups[$parent] = @{ HciPort = @(); AudioPort = @() }
        }
        $groups[$parent][$role] += $port.ToUpperInvariant()
    }
    foreach ($parent in @($groups.Keys | Sort-Object)) {
        $group = $groups[$parent]
        if ($group.HciPort.Count -ne 1 -or $group.AudioPort.Count -ne 1) { continue }
        [PSCustomObject]@{
            Key = $parent
            HciPort = $group.HciPort[0]
            AudioPort = $group.AudioPort[0]
            Display = 'NTPods IF820  |  Bluetooth {0}  |  Audio {1}' -f $group.HciPort[0], $group.AudioPort[0]
        }
    }
}

# Process callbacks run on .NET worker threads. No PowerShell/UI code runs in
# those callbacks; the UI timer drains a bounded, thread-safe queue instead.
Add-Type -TypeDefinition @'
using System;
using System.Collections.Concurrent;
using System.Diagnostics;
using System.IO;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;

public sealed class NTPodsIF820Host : IDisposable {
    private Process process;
    private readonly ConcurrentQueue<string> output = new ConcurrentQueue<string>();
    private readonly ConcurrentQueue<string> commands = new ConcurrentQueue<string>();
    private readonly AutoResetEvent commandReady = new AutoResetEvent(false);
    private Thread writer;
    private volatile bool stopping;
    private int queued;
    private int queuedCommands;
    private int dropped;
    public int DroppedLines { get { return Interlocked.Exchange(ref dropped, 0); } }
    public bool Running { get { return process != null && !process.HasExited; } }
    public int ExitCode { get { return process == null || !process.HasExited ? -1 : process.ExitCode; } }
    private void Enqueue(string line) {
        if (line == null) return;
        if (line.Length > 16384) { Interlocked.Increment(ref dropped); return; }
        if (Interlocked.Increment(ref queued) > 512) {
            Interlocked.Decrement(ref queued);
            Interlocked.Increment(ref dropped);
            return;
        }
        output.Enqueue(line);
    }
    public string ReadLine() {
        string line;
        if (!output.TryDequeue(out line)) return null;
        Interlocked.Decrement(ref queued);
        return line;
    }
    public void Start(string executable, string hciPort, string audioPort) {
        if (process != null) throw new InvalidOperationException("The audio companion is already started.");
        if (!Regex.IsMatch(hciPort, @"^COM[1-9][0-9]*$") ||
            !Regex.IsMatch(audioPort, @"^COM[1-9][0-9]*$") ||
            String.Equals(hciPort, audioPort, StringComparison.OrdinalIgnoreCase))
            throw new ArgumentException("Two distinct COM ports are required.");
        executable = Path.GetFullPath(executable);
        if (!File.Exists(executable)) throw new FileNotFoundException("Build the Windows audio companion first.", executable);
        ProcessStartInfo info = new ProcessStartInfo(executable,
            "--hci-port " + hciPort + " --audio-port " + audioPort);
        info.WorkingDirectory = Path.GetDirectoryName(executable);
        info.UseShellExecute = false;
        info.CreateNoWindow = true;
        info.WindowStyle = ProcessWindowStyle.Hidden;
        info.RedirectStandardInput = true;
        info.RedirectStandardOutput = true;
        info.RedirectStandardError = true;
        info.StandardOutputEncoding = Encoding.UTF8;
        info.StandardErrorEncoding = Encoding.UTF8;
        process = new Process();
        process.StartInfo = info;
        process.OutputDataReceived += delegate(object sender, DataReceivedEventArgs args) { Enqueue(args.Data); };
        process.ErrorDataReceived += delegate(object sender, DataReceivedEventArgs args) {
            if (args.Data != null) Enqueue("[host] " + args.Data);
        };
        try {
            if (!process.Start()) throw new IOException("Could not start the Windows audio companion.");
            process.StandardInput.AutoFlush = true;
            process.BeginOutputReadLine();
            process.BeginErrorReadLine();
            writer = new Thread(WriteCommands);
            writer.IsBackground = true;
            writer.Name = "NTPods command writer";
            writer.Start();
        } catch { process.Dispose(); process = null; throw; }
    }
    private void WriteCommands() {
        try {
            while (!stopping) {
                commandReady.WaitOne(100);
                string command;
                while (!stopping && commands.TryDequeue(out command)) {
                    Interlocked.Decrement(ref queuedCommands);
                    process.StandardInput.WriteLine(command);
                }
            }
        } catch (Exception error) {
            if (!stopping) Enqueue("[host] Command stream closed: " + error.Message);
        }
    }
    public void Send(string command) {
        if (!Running) throw new IOException("The audio companion has stopped.");
        if (command == null || command.Length > 4096 || command.Contains("\n") || command.Contains("\r"))
            throw new ArgumentException("Expected one bounded JSON command.");
        if (Interlocked.Increment(ref queuedCommands) > 32) {
            Interlocked.Decrement(ref queuedCommands);
            throw new IOException("The audio companion is not reading commands.");
        }
        commands.Enqueue(command);
        commandReady.Set();
    }
    public void Dispose() {
        if (process == null) return;
        try {
            if (!process.HasExited) {
                try { Send("{\"cmd\":\"quit\"}"); } catch (IOException) {}
                if (!process.WaitForExit(800)) {
                    process.Kill();
                    process.WaitForExit(800);
                }
            }
        } catch (InvalidOperationException) {} catch (IOException) {}
        finally {
            stopping = true;
            commandReady.Set();
            if (writer != null) writer.Join(500);
            process.Dispose(); process = null;
        }
    }
}
public static class NTPodsIF820Window {
    [System.Runtime.InteropServices.DllImport("user32.dll")]
    private static extern bool ShowWindow(IntPtr window, int command);
    [System.Runtime.InteropServices.DllImport("user32.dll")]
    public static extern bool IsWindowVisible(IntPtr window);
    [System.Runtime.InteropServices.DllImport("user32.dll")]
    public static extern bool IsIconic(IntPtr window);
    public static void EnsureVisible(IntPtr window, bool minimized) {
        // A hidden PowerShell launch supplies STARTUPINFO/SW_HIDE. Windows may
        // ignore the first ShowWindow command; the second is always explicit.
        int command = minimized ? 2 : 1; // SW_SHOWMINIMIZED / SW_SHOWNORMAL
        ShowWindow(window, command);
        ShowWindow(window, command);
    }
}
'@

if ($SelfTest) {
    function Assert-PanelTest([bool]$Condition, [string]$Name) {
        if (-not $Condition) { throw "Panel self-test failed: $Name" }
    }
    foreach ($command in @('status', 'pair', 'reconnect')) {
        $parsed = New-NTPodsCommand $command | ConvertFrom-Json
        Assert-PanelTest ($parsed.cmd -eq $command) "encode $command"
    }
    foreach ($mode in 1..4) {
        $parsed = New-NTPodsCommand anc $mode | ConvertFrom-Json
        Assert-PanelTest ($parsed.cmd -eq 'anc' -and $parsed.mode -eq $mode) "ANC mode $mode"
    }
    foreach ($enabled in @($true, $false)) {
        $parsed = New-NTPodsCommand 'heart_rate' -Enabled $enabled | ConvertFrom-Json
        Assert-PanelTest ($parsed.cmd -eq 'heart_rate' -and $parsed.enabled -is [bool] -and $parsed.enabled -eq $enabled) 'encode heart-rate toggle'
    }
    foreach ($invalid in @(0, 5, -1)) {
        $rejected = $false
        try { New-NTPodsCommand anc $invalid | Out-Null } catch { $rejected = $true }
        Assert-PanelTest $rejected "reject ANC mode $invalid"
    }
    $valid = '@NTPODS {"event":"status","protocol":1,"connected":true,"aacp":true,"mic":false,"anc":2,"left":0,"right":100,"case":-1,"hci_ready":true}'
    Assert-PanelTest ($null -ne (Read-NTPodsEvent $valid)) 'valid status'
    $hrLine = $valid.Replace('"hci_ready":true', '"hci_ready":true,"heart_rate_enabled":true,"heart_rate":88,"heart_rate_confidence":200,"heart_rate_age_ms":250,"heart_rate_state":"streaming"')
    $hrState = Read-NTPodsEvent $hrLine
    Assert-PanelTest ($null -ne $hrState) 'valid heart-rate status'
    Assert-PanelTest ((Get-NTPodsHeartRateDisplay $hrState).Value -eq '88 BPM') 'fresh heart-rate reading'
    Assert-PanelTest ((Get-NTPodsHeartRateDisplay $hrState 4750).Value -eq '88 BPM') 'heart-rate freshness boundary'
    Assert-PanelTest ((Get-NTPodsHeartRateDisplay $hrState 4751).Value -eq '-- BPM') 'heart-rate expires without status refresh'
    foreach ($inactive in @($hrLine.Replace('"heart_rate_enabled":true', '"heart_rate_enabled":false'),
        $hrLine.Replace('"heart_rate":88', '"heart_rate":-1'), $hrLine.Replace('"heart_rate_confidence":200', '"heart_rate_confidence":-1'),
        $hrLine.Replace('"heart_rate_age_ms":250', '"heart_rate_age_ms":-1'), $hrLine.Replace('"heart_rate_state":"streaming"', '"heart_rate_state":"warming_up"'),
        $hrLine.Replace('"connected":true', '"connected":false'))) {
        Assert-PanelTest ((Get-NTPodsHeartRateDisplay (Read-NTPodsEvent $inactive)).Value -eq '-- BPM') 'no inactive, uncertain or disconnected reading'
    }
    foreach ($badHeart in @($hrLine.Replace('"heart_rate":88', '"heart_rate":221'),
        $hrLine.Replace('"heart_rate_confidence":200', '"heart_rate_confidence":127'),
        $hrLine.Replace('"heart_rate_age_ms":250', '"heart_rate_age_ms":-2'),
        $hrLine.Replace('"heart_rate_enabled":true', '"heart_rate_enabled":"true"'),
        $hrLine.Replace('"heart_rate_state":"streaming"', '"heart_rate_state":"invented"'))) {
        Assert-PanelTest ($null -eq (Read-NTPodsEvent $badHeart)) 'reject malformed heart-rate status'
    }
    Assert-PanelTest (-not (Get-NTPodsHeartRateDisplay (Read-NTPodsEvent $valid)).Supported) 'old host has no heart-rate data'
    Assert-PanelTest (Test-NTPodsControllerReady (Read-NTPodsEvent $valid)) 'controller ready'
    Assert-PanelTest (-not (Test-NTPodsControllerReady (Read-NTPodsEvent ($valid.Replace('"hci_ready":true', '"hci_ready":false'))))) 'controller starting'
    Assert-PanelTest (-not (Test-NTPodsControllerReady (Read-NTPodsEvent ($valid.Replace(',"hci_ready":true', ''))))) 'missing ready flag never enables controls'
    Assert-PanelTest ($null -ne (Read-NTPodsEvent '@NTPODS {"event":"error","error":"Bluetooth controller unavailable."}')) 'host error event'
    Assert-PanelTest ((Get-NTPodsPeerActivity '[A2DP] connect peer=01:02:03:04:05:06 cid=0x0001 status=0x00 SDP=ready->busy') -eq 'connecting') 'known peer attempt'
    Assert-PanelTest ((Get-NTPodsPeerActivity '[A2DP] connect peer=01:02:03:04:05:06 cid=0x0001 status=0x0c SDP=busy->busy') -eq 'failed') 'failed peer attempt'
    Assert-PanelTest ($null -eq (Get-NTPodsPeerActivity 'Device found: 01:02:03:04:05:06')) 'discovery alone is not connecting'
    foreach ($bad in @('ordinary log', '@NTPODS broken', '@NTPODS {"event":"status"}',
        $valid.Replace('"left":0', '"left":255'), $valid.Replace('"anc":2', '"anc":9'),
        $valid.Replace('"connected":true', '"connected":"true"'),
        $valid.Replace('"hci_ready":true', '"hci_ready":"true"'),
        $valid.Replace('"right":100', '"right":50.5'), $valid.Replace('"protocol":1', '"protocol":99'),
        '@NTPODS {"event":"error","error":true}', '@NTPODS {"event":"error","error":""}',
        '@NTPODS {"event":"ack","cmd":"erase","ok":true}')) {
        Assert-PanelTest ($null -eq (Read-NTPodsEvent $bad)) 'reject malformed event'
    }
    $fixtures = @(
        [PSCustomObject]@{DeviceID='COM9';PNPDeviceID='USB\VID_CAFE&PID_4012&MI_00\B&1234&0&0000'},
        [PSCustomObject]@{DeviceID='COM10';PNPDeviceID='USB\VID_CAFE&PID_4012&MI_02\B&1234&0&0002'},
        [PSCustomObject]@{DeviceID='COM7';PNPDeviceID='USB\VID_3016&PID_0008&MI_01\B&5678&0&0001'},
        [PSCustomObject]@{DeviceID='COM11';PNPDeviceID='USB\VID_CAFE&PID_4012&MI_02\B&ABCD&0&0002'}
    )
    $pairs = @(Get-NTPodsDonglePairs $fixtures)
    Assert-PanelTest ($pairs.Count -eq 1 -and $pairs[0].HciPort -eq 'COM9' -and $pairs[0].AudioPort -eq 'COM10') 'only a complete matching dongle'
    Assert-PanelTest (@(Get-NTPodsDonglePairs @($fixtures[0], $fixtures[3])).Count -eq 0) 'never combine two devices'
    Assert-PanelTest (@(Get-NTPodsDonglePairs @($fixtures[0], $fixtures[0], $fixtures[1])).Count -eq 0) 'reject ambiguous interfaces'
    Assert-PanelTest ((Format-NTPodsBattery -1) -eq '--') 'unknown battery'
    $transport = New-Object NTPodsIF820Host
    try {
        $rejected = $false
        try { $transport.Start($hostPath, 'COM7 --extra', 'COM8') } catch { $rejected = $true }
        Assert-PanelTest $rejected 'reject invalid port argument before starting process'
    } finally { $transport.Dispose() }
    Write-Output 'IF820 panel self-test passed (events, commands, exact device pairing, process argument validation; no ports opened).'
    return
}

Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing
[System.Windows.Forms.Application]::EnableVisualStyles()
$script:bridge = $null
$script:activeKey = $null
$script:lastStatus = [DateTime]::MinValue
$script:lastPoll = [DateTime]::MinValue
$script:lastRefresh = [DateTime]::MinValue
$script:openedAt = [DateTime]::MinValue
$script:lastState = $null
$script:hostError = $null
$script:peerActivity = $null
$script:peerActivityAt = [DateTime]::MinValue
$script:closing = $false
$script:modeNames = @('Unknown', 'Off', 'Noise cancellation', 'Transparency', 'Adaptive')
$script:manualStop = $false
$script:failedKey = $null
$script:updatingHeartRate = $false
$script:diagnosticsShown = $false
$script:integratedOwner = $false

$form = New-Object System.Windows.Forms.Form
$form.Text = 'NTPods | IF820'
$form.ClientSize = New-Object System.Drawing.Size(790, 674)
$form.MinimumSize = New-Object System.Drawing.Size(806, 713)
$form.StartPosition = 'CenterScreen'
if ($StartMinimized) { $form.WindowState = [System.Windows.Forms.FormWindowState]::Minimized }
$form.BackColor = [System.Drawing.Color]::FromArgb(245, 247, 250)
$form.Font = New-Object System.Drawing.Font('Segoe UI', 10)

function Add-PanelLabel([string]$Text, [int]$X, [int]$Y, [int]$Width, [int]$Height = 26) {
    $label = New-Object System.Windows.Forms.Label
    $label.Text = $Text
    $label.Location = New-Object System.Drawing.Point($X, $Y)
    $label.Size = New-Object System.Drawing.Size($Width, $Height)
    $label.ForeColor = [System.Drawing.Color]::FromArgb(35, 45, 60)
    $form.Controls.Add($label)
    return $label
}
function Add-PanelButton([string]$Text, [int]$X, [int]$Y, [int]$Width) {
    $button = New-Object System.Windows.Forms.Button
    $button.Text = $Text
    $button.Location = New-Object System.Drawing.Point($X, $Y)
    $button.Size = New-Object System.Drawing.Size($Width, 36)
    $button.FlatStyle = 'Flat'
    $button.BackColor = [System.Drawing.Color]::White
    $button.FlatAppearance.BorderColor = [System.Drawing.Color]::FromArgb(208, 216, 226)
    $form.Controls.Add($button)
    return $button
}

$title = Add-PanelLabel 'NTPods' 24 18 300 36
$title.Font = New-Object System.Drawing.Font('Segoe UI', 20, [System.Drawing.FontStyle]::Bold)
$subtitle = Add-PanelLabel 'Ezurio IF820  |  AirPods Pro 3  |  Windows audio companion' 26 58 740
$subtitle.ForeColor = [System.Drawing.Color]::FromArgb(95, 108, 125)
$portHint = Add-PanelLabel 'Connect the IF820 with NTPods firmware.' 24 95 740
$ports = New-Object System.Windows.Forms.ComboBox
$ports.Location = New-Object System.Drawing.Point(24, 126)
$ports.Size = New-Object System.Drawing.Size(460, 30)
$ports.DropDownStyle = 'DropDownList'
$ports.DisplayMember = 'Display'
$form.Controls.Add($ports)
$refreshButton = Add-PanelButton 'Refresh' 496 122 104
$connectButton = Add-PanelButton 'Start audio' 612 122 154
$autoStart = New-Object System.Windows.Forms.CheckBox
$autoStart.Text = 'Start audio when this dongle is connected'
$autoStart.Location = New-Object System.Drawing.Point(24, 168)
$autoStart.Size = New-Object System.Drawing.Size(740, 27)
$autoStart.Checked = -not $NoAutoStart
$form.Controls.Add($autoStart)
$connectionLabel = Add-PanelLabel 'Audio companion stopped' 24 210 740 25
$connectionLabel.Font = New-Object System.Drawing.Font('Segoe UI', 11, [System.Drawing.FontStyle]::Bold)
$micLabel = Add-PanelLabel 'Microphone: --' 24 242 740 24
$batteryLabel = Add-PanelLabel 'Left  --       Right  --       Case  --' 24 277 740 35
$batteryLabel.Font = New-Object System.Drawing.Font('Segoe UI', 15)
$batteryHint = Add-PanelLabel 'Waiting for AirPods battery data.' 24 314 740 21
$batteryHint.Font = New-Object System.Drawing.Font('Segoe UI', 9)
$batteryHint.ForeColor = [System.Drawing.Color]::FromArgb(95, 108, 125)
$noiseLabel = Add-PanelLabel 'Noise control: unknown' 24 348 740 27
$script:modeButtons = @()
for ($mode = 1; $mode -le 4; $mode++) {
    $button = Add-PanelButton $script:modeNames[$mode] (24 + ($mode - 1) * 188) 384 178
    $button.Tag = $mode
    $button.Enabled = $false
    $button.Add_Click({ Send-PanelCommand 'anc' ([int]$this.Tag) })
    $script:modeButtons += $button
}
$pairButton = Add-PanelButton 'Pair AirPods' 24 436 178
$reconnectButton = Add-PanelButton 'Reconnect' 212 436 178
$pairButton.Enabled = $false
$reconnectButton.Enabled = $false
$audioButton = Add-PanelButton 'Windows sound settings' 504 436 262
$heartRateCard = New-Object System.Windows.Forms.GroupBox
$heartRateCard.Text = 'Heart rate'
$heartRateCard.Location = New-Object System.Drawing.Point(24, 494)
$heartRateCard.Size = New-Object System.Drawing.Size(742, 120)
$heartRateCard.BackColor = [System.Drawing.Color]::White
$form.Controls.Add($heartRateCard)
$heartRateValue = New-Object System.Windows.Forms.Label
$heartRateValue.Text = '-- BPM'
$heartRateValue.Location = New-Object System.Drawing.Point(18, 33)
$heartRateValue.Size = New-Object System.Drawing.Size(170, 48)
$heartRateValue.Font = New-Object System.Drawing.Font('Segoe UI', 25, [System.Drawing.FontStyle]::Bold)
$heartRateCard.Controls.Add($heartRateValue)
$heartRateDetail = New-Object System.Windows.Forms.Label
$heartRateDetail.Text = 'Waiting for companion'
$heartRateDetail.Location = New-Object System.Drawing.Point(200, 38)
$heartRateDetail.Size = New-Object System.Drawing.Size(330, 28)
$heartRateCard.Controls.Add($heartRateDetail)
$heartRateToggle = New-Object System.Windows.Forms.CheckBox
$heartRateToggle.Text = 'Enable heart rate'
$heartRateToggle.Location = New-Object System.Drawing.Point(552, 36)
$heartRateToggle.Size = New-Object System.Drawing.Size(174, 30)
$heartRateToggle.Enabled = $false
$heartRateCard.Controls.Add($heartRateToggle)
$heartRateNote = New-Object System.Windows.Forms.Label
$heartRateNote.Text = 'Wear both AirPods. Live session only; off when the companion restarts.'
$heartRateNote.Location = New-Object System.Drawing.Point(18, 87)
$heartRateNote.Size = New-Object System.Drawing.Size(706, 22)
$heartRateNote.Font = New-Object System.Drawing.Font('Segoe UI', 9)
$heartRateNote.ForeColor = [System.Drawing.Color]::FromArgb(95, 108, 125)
$heartRateCard.Controls.Add($heartRateNote)
$note = Add-PanelLabel 'Keep this companion open for audio. Minimize to keep it running.' 24 634 588 28
$note.Font = New-Object System.Drawing.Font('Segoe UI', 9)
$diagnosticsButton = Add-PanelButton 'Show diagnostics' 624 634 142
$diagnosticsButton.Height = 28
$diagnosticsButton.Font = New-Object System.Drawing.Font('Segoe UI', 9)
$logBox = New-Object System.Windows.Forms.TextBox
$logBox.Location = New-Object System.Drawing.Point(24, 674)
$logBox.Size = New-Object System.Drawing.Size(742, 62)
$logBox.Visible = $false
$logBox.Multiline = $true
$logBox.ReadOnly = $true
$logBox.ScrollBars = 'Vertical'
$logBox.BackColor = [System.Drawing.Color]::White
$logBox.Font = New-Object System.Drawing.Font('Consolas', 9)
$logBox.Anchor = 'Top, Left, Right'
$form.Controls.Add($logBox)

function Add-PanelLog([string]$Message) {
    if ($Message.Length -gt 4096) { $Message = $Message.Substring(0, 4096) + ' [truncated]' }
    if ($logBox.TextLength -gt 64000) { $logBox.Text = $logBox.Text.Substring($logBox.TextLength - 32000) }
    $logBox.AppendText(('[{0:HH:mm:ss}] {1}{2}' -f [DateTime]::Now, $Message, [Environment]::NewLine))
}
function Set-PanelDiagnostics([bool]$Visible) {
    $script:diagnosticsShown = $Visible
    $logBox.Visible = $Visible
    $diagnosticsButton.Text = if ($Visible) { 'Hide diagnostics' } else { 'Show diagnostics' }
    $height = if ($Visible) { 760 } else { 674 }
    $form.MinimumSize = New-Object System.Drawing.Size(806, ($height + 39))
    $form.ClientSize = New-Object System.Drawing.Size($form.ClientSize.Width, $height)
}
function Reset-PanelState {
    $script:lastState = $null
    $script:lastStatus = [DateTime]::MinValue
    $script:peerActivity = $null
    $script:peerActivityAt = [DateTime]::MinValue
    $batteryLabel.Text = 'Left  --       Right  --       Case  --'
    $batteryHint.Text = 'Waiting for AirPods battery data.'
    $noiseLabel.Text = 'Noise control: unknown'
    $micLabel.Text = 'Microphone: --'
    foreach ($button in $script:modeButtons) {
        $button.Enabled = $false
        $button.BackColor = [System.Drawing.Color]::White
    }
    $pairButton.Enabled = $false
    $reconnectButton.Enabled = $false
    Update-PanelHeartRate
}
function Stop-PanelHost([string]$Reason = 'Audio companion stopped.') {
    if ($null -ne $script:bridge) {
        try { $script:bridge.Dispose() } catch { }
        $script:bridge = $null
    }
    $script:activeKey = $null
    Reset-PanelState
    $connectButton.Text = 'Start audio'
    $ports.Enabled = $true
    $refreshButton.Enabled = $true
    $connectionLabel.Text = if ($script:hostError) { 'Companion error | ' + $script:hostError } else { 'Audio companion stopped' }
    if (-not $script:closing) { Add-PanelLog $Reason }
}
function Send-PanelCommand([string]$Command, [int]$Mode = 0, [bool]$Enabled = $false) {
    if ($null -eq $script:bridge) { return }
    try {
        $script:bridge.Send((New-NTPodsCommand $Command $Mode -Enabled $Enabled))
        if ($Command -ne 'status') { Add-PanelLog ("Requested: " + $Command) }
    } catch {
        $script:failedKey = $script:activeKey
        Stop-PanelHost ("Companion command failed: " + $_.Exception.Message)
    }
}
function Update-PanelHeartRate {
    $age = if ($script:lastStatus -eq [DateTime]::MinValue) { 0 } else { [long]([DateTime]::UtcNow - $script:lastStatus).TotalMilliseconds }
    $display = Get-NTPodsHeartRateDisplay $script:lastState $age
    $heartRateValue.Text = $display.Value
    $heartRateDetail.Text = $display.Detail
    $script:updatingHeartRate = $true
    try { $heartRateToggle.Checked = $display.Enabled } finally { $script:updatingHeartRate = $false }
    $heartRateToggle.Enabled = $display.Supported -and (Test-NTPodsControllerReady $script:lastState) -and
        ($display.Enabled -or ($script:lastState.connected -and $script:lastState.aacp)) -and -not $script:hostError
}
function Update-PanelConnection {
    $State = $script:lastState
    if ($script:hostError) { $connectionLabel.Text = 'Companion error | ' + $script:hostError; return }
    if (-not (Test-NTPodsControllerReady $State)) { $connectionLabel.Text = 'Starting Bluetooth | waiting for controller'; return }
    if ($State.connected -and $State.aacp) { $connectionLabel.Text = 'AirPods connected | controls ready' }
    elseif ($State.connected) { $connectionLabel.Text = 'Bluetooth connected | waiting for AirPods controls' }
    elseif ($null -ne $State.PSObject.Properties['connecting'] -and $State.connecting) { $connectionLabel.Text = 'Connecting to AirPods | waiting for pairing and audio' }
    elseif ($script:peerActivity -eq 'connecting' -and ([DateTime]::UtcNow - $script:peerActivityAt).TotalSeconds -lt 30) { $connectionLabel.Text = 'Connecting to AirPods | waiting for pairing and audio' }
    elseif ($script:peerActivity -eq 'failed') { $connectionLabel.Text = 'AirPods connection failed | check pairing mode and retry' }
    elseif (($null -ne $State.PSObject.Properties['scanning'] -and $State.scanning) -or $script:peerActivity -eq 'scanning') { $connectionLabel.Text = 'Searching for AirPods | open case and double-tap front for white light' }
    else { $connectionLabel.Text = 'Dongle ready | AirPods disconnected' }
}
function Apply-PanelStatus($State) {
    $script:lastState = $State
    $script:lastStatus = [DateTime]::UtcNow
    if ($State.connected -or -not (Test-NTPodsControllerReady $State)) { $script:peerActivity = $null }
    Update-PanelConnection
    $ready = (Test-NTPodsControllerReady $State) -and -not $script:hostError
    $micLabel.Text = if ($State.mic) { 'Microphone: streaming' } else { 'Microphone: idle' }
    $batteryLabel.Text = 'Left  {0}       Right  {1}       Case  {2}' -f
        (Format-NTPodsBattery $State.left), (Format-NTPodsBattery $State.right), (Format-NTPodsBattery $State.case)
    $batteryHint.Text = if ($State.left -lt 0 -and $State.right -lt 0 -and $State.case -lt 0) {
        'Waiting for AirPods battery data.'
    } elseif ($State.case -lt 0) { 'Case level appears when reported by the AirPods.' } else { 'Battery levels reported by the AirPods.' }
    $noiseLabel.Text = 'Noise control: ' + $script:modeNames[$State.anc]
    foreach ($button in $script:modeButtons) {
        $button.Enabled = $ready -and $State.connected -and $State.aacp
        $button.BackColor = if ([int]$button.Tag -eq $State.anc) {
            [System.Drawing.Color]::FromArgb(217, 232, 253)
        } else { [System.Drawing.Color]::White }
    }
    $pairButton.Enabled = $ready
    $reconnectButton.Enabled = $ready
    Update-PanelHeartRate
}
function Test-IntegratedOwner {
    try {
        $lease = [System.Threading.Mutex]::OpenExisting('Local\NTPodsIF820.Integrated')
        $lease.Dispose()
        return $true
    } catch [System.Threading.WaitHandleCannotBeOpenedException] { return $false }
}
function Start-PanelHost {
    if (Test-IntegratedOwner) { return }
    if ($null -ne $script:bridge -or $ports.SelectedIndex -lt 0) { return }
    $selected = $ports.SelectedItem
    try {
        $script:hostError = $null
        $script:activeKey = $selected.Key
        $script:bridge = New-Object NTPodsIF820Host
        $script:bridge.Start($hostPath, $selected.HciPort, $selected.AudioPort)
        $script:openedAt = [DateTime]::UtcNow
        $script:lastPoll = [DateTime]::MinValue
        Reset-PanelState
        $connectButton.Text = 'Stop audio'
        $ports.Enabled = $false
        $refreshButton.Enabled = $false
        $connectionLabel.Text = 'Starting audio companion | waiting for Bluetooth'
        Add-PanelLog ('Started companion on {0} and {1}.' -f $selected.HciPort, $selected.AudioPort)
    } catch {
        $script:failedKey = $selected.Key
        Stop-PanelHost ('Could not start companion: ' + $_.Exception.Message)
    }
}
function Refresh-PanelPorts {
    if ($null -ne $script:bridge) { return }
    $previousKey = if ($ports.SelectedIndex -ge 0) { $ports.SelectedItem.Key } else { $null }
    $ports.Items.Clear()
    try { $devices = @(Get-CimInstance Win32_SerialPort -ErrorAction Stop) }
    catch {
        $portHint.Text = 'USB device discovery unavailable. Check access to Windows device information.'
        return
    }
    $pairs = @(Get-NTPodsDonglePairs $devices)
    foreach ($pair in $pairs) {
        $index = $ports.Items.Add($pair)
        if ($pair.Key -eq $previousKey) { $ports.SelectedIndex = $index }
    }
    if ($pairs.Count -eq 1) { $ports.SelectedIndex = 0 }
    $stock = @($devices | Where-Object { $_.PNPDeviceID -match '^USB\\VID_3016&PID_0008&' })
    if ($pairs.Count -eq 0) {
        $portHint.Text = if ($stock.Count -gt 0) {
            'IF820 detected with factory firmware. Flash NTPods firmware before starting audio.'
        } else { 'Connect the IF820 with NTPods firmware. Waiting for both USB interfaces.' }
        # A physical unplug/replug is allowed to retry a failed session.
        $script:failedKey = $null
    } elseif ($pairs.Count -eq 1) {
        $portHint.Text = 'NTPods IF820 detected. Select NTPods IF820 for Windows sound output and input.'
    } else { $portHint.Text = 'Multiple NTPods dongles found. Select the intended dongle, then Start audio.' }
    if ($pairs.Count -eq 1 -and $autoStart.Checked -and -not $script:manualStop -and
        $script:failedKey -ne $pairs[0].Key) { Start-PanelHost }
}
function Read-PanelHostLine([string]$Line) {
    $event = Read-NTPodsEvent $Line
    if ($null -ne $event) {
        if ($event.event -eq 'status') { Apply-PanelStatus $event }
        elseif ($event.event -eq 'error') {
            $script:hostError = $event.error
            Add-PanelLog ('Companion error: ' + $event.error)
            Reset-PanelState
            Update-PanelConnection
        } elseif ($event.cmd -ne 'status') {
            if ($event.ok) { Add-PanelLog ("Accepted: " + $event.cmd) }
            else {
                $reason = if ($null -ne $event.PSObject.Properties['error'] -and $event.error) { $event.error } else { 'Command rejected' }
                Add-PanelLog ('{0}: {1}' -f $event.cmd, $reason)
            }
        }
    } elseif ($Line.Length -gt 0) {
        Add-PanelLog $Line
        $activity = Get-NTPodsPeerActivity $Line
        if ($activity) {
            $script:peerActivity = $activity
            $script:peerActivityAt = [DateTime]::UtcNow
            Update-PanelConnection
        }
    }
}
function Read-PanelHostOutput {
    if ($null -eq $script:bridge) { return }
    for ($i = 0; $i -lt 100; $i++) {
        $line = $script:bridge.ReadLine()
        if ($null -eq $line) { break }
        Read-PanelHostLine $line
    }
    $dropped = $script:bridge.DroppedLines
    if ($dropped -gt 0) { Add-PanelLog ("Discarded $dropped excess diagnostic lines; requesting current status.") }
}

$refreshButton.Add_Click({ $script:failedKey = $null; Refresh-PanelPorts })
$connectButton.Add_Click({
    if ($null -ne $script:bridge) { $script:manualStop = $true; Stop-PanelHost; return }
    if ($ports.SelectedIndex -lt 0) { Add-PanelLog 'Connect and select a flashed NTPods IF820 first.'; return }
    $script:manualStop = $false
    $script:failedKey = $null
    Start-PanelHost
})
$autoStart.Add_CheckedChanged({ if ($autoStart.Checked) { $script:manualStop = $false; $script:failedKey = $null } })
$pairButton.Add_Click({ Send-PanelCommand 'pair' })
$reconnectButton.Add_Click({ Send-PanelCommand 'reconnect' })
$heartRateToggle.Add_CheckedChanged({
    if (-not $script:updatingHeartRate) { Send-PanelCommand 'heart_rate' -Enabled $heartRateToggle.Checked }
})
$diagnosticsButton.Add_Click({
    Set-PanelDiagnostics (-not $script:diagnosticsShown)
})
$audioButton.Add_Click({
    try { Start-Process 'ms-settings:sound' }
    catch { Add-PanelLog ('Could not open sound settings: ' + $_.Exception.Message) }
})
$timer = New-Object System.Windows.Forms.Timer
$timer.Interval = 100
$timer.Add_Tick({
    try {
        $now = [DateTime]::UtcNow
        if (Test-IntegratedOwner) {
            if ($null -ne $script:bridge) { Stop-PanelHost 'Released the dongle to the main NTPods app.' }
            $script:integratedOwner = $true
            $connectionLabel.Text = 'Main NTPods app active | quit it to use this panel'
            $connectButton.Enabled = $false
            return
        }
        if ($script:integratedOwner) {
            $script:integratedOwner = $false
            $script:failedKey = $null
            $script:lastRefresh = [DateTime]::MinValue
            $connectButton.Enabled = $true
        }
        if ($null -eq $script:bridge) {
            if (($now - $script:lastRefresh).TotalSeconds -ge 3) {
                $script:lastRefresh = $now
                Refresh-PanelPorts
            }
            return
        }
        Read-PanelHostOutput
        Update-PanelHeartRate
        if (-not $script:bridge.Running) {
            $code = $script:bridge.ExitCode
            $script:failedKey = $script:activeKey
            Stop-PanelHost ("Audio companion exited (code $code). Check the log, then Start audio to retry.")
            return
        }
        if (($now - $script:lastPoll).TotalSeconds -ge 1) {
            $script:lastPoll = $now
            Send-PanelCommand 'status'
        }
        if ($null -ne $script:bridge -and -not $script:hostError -and ($now - $script:openedAt).TotalSeconds -gt 8 -and
            ($now - $script:lastStatus).TotalSeconds -gt 8) {
            Reset-PanelState
            $connectionLabel.Text = 'No current companion response | controls unavailable'
        }
    } catch {
        $script:failedKey = $script:activeKey
        Stop-PanelHost ('Audio companion error: ' + $_.Exception.Message)
    }
})
$form.Add_Shown({
    # Defer until the initial WinForms show has completed so the parent process's
    # hidden startup flag cannot hide the controls or its minimized taskbar entry.
    [void]$form.BeginInvoke([System.Windows.Forms.MethodInvoker]{
        $form.ShowInTaskbar = $true
        $form.WindowState = if ($StartMinimized) { [System.Windows.Forms.FormWindowState]::Minimized } else { [System.Windows.Forms.FormWindowState]::Normal }
        [NTPodsIF820Window]::EnsureVisible($form.Handle, [bool]$StartMinimized)
        if (-not $StartMinimized) { $form.Activate() }
    })
    if (-not $UiSmokeTest) { Refresh-PanelPorts; $timer.Start() }
})
$form.Add_FormClosed({
    $script:closing = $true
    $timer.Stop()
    Stop-PanelHost
})
Add-PanelLog 'The Windows companion handles Bluetooth audio. Keep it running while using the dongle.'
if ($UiSmokeTest) {
    try {
        if ($StartMinimized -and $form.WindowState -ne [System.Windows.Forms.FormWindowState]::Minimized) { throw 'Start minimized state failed.' }
        $state = Read-NTPodsEvent '@NTPODS {"event":"status","connected":true,"aacp":true,"mic":true,"anc":2,"left":85,"right":82,"case":-1,"hci_ready":true,"heart_rate_enabled":true,"heart_rate":88,"heart_rate_confidence":200,"heart_rate_age_ms":250,"heart_rate_state":"streaming"}'
        Apply-PanelStatus $state
        if (-not $script:modeButtons[1].Enabled -or $noiseLabel.Text -ne 'Noise control: Noise cancellation' -or
            $batteryLabel.Text -ne 'Left  85%       Right  82%       Case  --' -or
            $micLabel.Text -ne 'Microphone: streaming') { throw 'Connected UI state failed.' }
        if ($heartRateValue.Text -ne '88 BPM' -or -not $heartRateToggle.Checked -or -not $heartRateToggle.Enabled) { throw 'Live heart-rate UI failed.' }
        $script:lastStatus = [DateTime]::UtcNow.AddSeconds(-6)
        Update-PanelHeartRate
        if ($heartRateValue.Text -ne '-- BPM') { throw 'Heart-rate UI retained a stale value.' }
        Apply-PanelStatus $state
        if ($PreviewPath) {
            $form.PerformLayout()
            $bitmap = New-Object System.Drawing.Bitmap($form.ClientSize.Width, $form.ClientSize.Height)
            try {
                $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
                try { $graphics.Clear($form.BackColor) } finally { $graphics.Dispose() }
                foreach ($control in $form.Controls) {
                    if ($control -eq $logBox -and -not $script:diagnosticsShown) { continue }
                    $control.DrawToBitmap($bitmap, $control.Bounds)
                    foreach ($child in $control.Controls) {
                        $bounds = New-Object System.Drawing.Rectangle(($control.Left + $child.Left), ($control.Top + $child.Top), $child.Width, $child.Height)
                        $child.DrawToBitmap($bitmap, $bounds)
                    }
                }
                $bitmap.Save([System.IO.Path]::GetFullPath($PreviewPath), [System.Drawing.Imaging.ImageFormat]::Png)
            } finally { $bitmap.Dispose() }
        }
        $waitingLine = '@NTPODS {"event":"status","connected":false,"aacp":false,"mic":false,"anc":0,"left":-1,"right":-1,"case":-1,"hci_ready":false}'
        Read-PanelHostLine $waitingLine
        if ($pairButton.Enabled -or $reconnectButton.Enabled -or $connectionLabel.Text -notlike 'Starting Bluetooth*') { throw 'Controller startup gating failed.' }
        if ($heartRateValue.Text -ne '-- BPM' -or $heartRateToggle.Enabled -or $heartRateToggle.Checked -or
            $batteryHint.Text -ne 'Waiting for AirPods battery data.') { throw 'Unknown telemetry UI state failed.' }
        Read-PanelHostLine ($waitingLine.Replace('"hci_ready":false', '"hci_ready":true'))
        if (-not $pairButton.Enabled -or -not $reconnectButton.Enabled) { throw 'Ready controller controls failed.' }
        Read-PanelHostLine 'Start scanning...'
        if ($connectionLabel.Text -notlike 'Searching for AirPods*') { throw 'Scanning state failed.' }
        Read-PanelHostLine '[A2DP] connect peer=01:02:03:04:05:06 cid=0x0001 status=0x00 SDP=ready->busy'
        Read-PanelHostLine ($waitingLine.Replace('"hci_ready":false', '"hci_ready":true'))
        if ($connectionLabel.Text -notlike 'Connecting to AirPods*') { throw 'Peer attempt did not survive a status refresh.' }
        Read-PanelHostLine 'AVDTP source signaling connection failed: status 5'
        if ($connectionLabel.Text -notlike 'AirPods connection failed*') { throw 'Peer failure state failed.' }
        Read-PanelHostLine '@NTPODS {"event":"error","error":"Bluetooth controller unavailable. Check the HCI port and dongle firmware."}'
        if ($pairButton.Enabled -or $reconnectButton.Enabled -or $connectionLabel.Text -notlike 'Companion error*' -or
            $logBox.Text -notlike '*Companion error: Bluetooth controller unavailable.*') { throw 'Readable host error failed.' }
        Stop-PanelHost 'Test host exited.'
        if ($connectionLabel.Text -notlike 'Companion error*') { throw 'Host exit hid the error.' }
        $script:hostError = $null
        Reset-PanelState
        if ($script:modeButtons[1].Enabled -or $pairButton.Enabled -or $reconnectButton.Enabled) { throw 'Disconnected UI state failed.' }
        # Exercise the real Shown callback with discovery/host start suppressed.
        $form.Show()
        [System.Windows.Forms.Application]::DoEvents()
        if (-not [NTPodsIF820Window]::IsWindowVisible($form.Handle) -or
            [NTPodsIF820Window]::IsIconic($form.Handle) -ne [bool]$StartMinimized) { throw 'Native window visibility/state failed.' }
        if ($script:diagnosticsShown -or $logBox.Visible) { throw 'Diagnostics should be collapsed initially.' }
        Set-PanelDiagnostics $true
        if (-not $logBox.Visible -or $diagnosticsButton.Text -ne 'Hide diagnostics' -or
            $form.ClientSize.Height -ne 760) { throw 'Expanded diagnostics layout failed.' }
        Set-PanelDiagnostics $false
        if ($logBox.Visible -or $diagnosticsButton.Text -ne 'Show diagnostics' -or
            $form.ClientSize.Height -ne 674) { throw 'Collapsed diagnostics layout failed.' }
        $form.Hide()
        Write-Output 'IF820 panel UI smoke test passed (native window visibility, controller gating, scan/connect/failure, readable host errors, live/stale heart rate, diagnostics layout; no ports opened).'
    } finally { $timer.Dispose(); $form.Dispose() }
    return
}
# One panel owns the companion per interactive user session. Startup and a
# manual launch must not race to open the same serial interfaces.
$createdInstance = $false
$userSid = [System.Security.Principal.WindowsIdentity]::GetCurrent().User.Value
$panelMutex = [System.Threading.Mutex]::new($true, ('Local\NTPodsIF820.Controls.' + $userSid), [ref]$createdInstance)
if (-not $createdInstance) {
    $panelMutex.Dispose()
    $timer.Dispose()
    $form.Dispose()
    if (-not $StartMinimized) {
        [void][System.Windows.Forms.MessageBox]::Show('NTPods IF820 is already running. Restore its control panel from the Windows taskbar.', 'NTPods IF820')
    }
    return
}
try { [void]$form.ShowDialog() }
finally {
    $script:closing = $true
    Stop-PanelHost
    $timer.Dispose()
    $form.Dispose()
    $panelMutex.ReleaseMutex()
    $panelMutex.Dispose()
}
