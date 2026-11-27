# NTPods Pico 2 W control panel. Requires only Windows PowerShell 5.1 and .NET.
# USB audio works independently of this panel. Closing it does not stop audio.
[CmdletBinding()]
param([switch]$SelfTest, [switch]$UiSmokeTest, [string]$PreviewPath)

Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'

function New-NTPodsCommand {
    param([ValidateSet('status', 'anc', 'pair', 'reconnect')][string]$Command, [int]$Mode = 0)
    $body = [ordered]@{ cmd = $Command }
    if ($Command -eq 'anc') {
        if ($Mode -lt 1 -or $Mode -gt 4) { throw 'Noise-control mode must be 1 through 4.' }
        $body.mode = $Mode
    }
    return ($body | ConvertTo-Json -Compress)
}

function Read-NTPodsEvent {
    param([string]$Line)
    if (-not $Line.StartsWith('@NTPODS ') -or $Line.Length -gt 4096) { return $null }
    try { $message = $Line.Substring(8) | ConvertFrom-Json -ErrorAction Stop }
    catch { return $null }
    if ($null -eq $message -or $null -eq $message.PSObject.Properties['event']) { return $null }
    switch ($message.event) {
        'status' {
            foreach ($field in @('connected', 'aacp', 'mic')) {
                if ($null -eq $message.PSObject.Properties[$field] -or $message.$field -isnot [bool]) { return $null }
            }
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
                $message.cmd -notin @('status', 'anc', 'pair', 'reconnect') -or
                $null -eq $message.PSObject.Properties['ok'] -or $message.ok -isnot [bool]) { return $null }
            if ($null -ne $message.PSObject.Properties['error'] -and $message.error -isnot [string]) { return $null }
            return $message
        }
        default { return $null }
    }
}

function Format-NTPodsBattery {
    param([int]$Level)
    if ($Level -lt 0) { return '--' }
    return ('{0}%' -f $Level)
}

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
    foreach ($invalid in @(0, 5, -1)) {
        $rejected = $false
        try { New-NTPodsCommand anc $invalid | Out-Null } catch { $rejected = $true }
        Assert-PanelTest $rejected "reject ANC mode $invalid"
    }
    $valid = '@NTPODS {"event":"status","connected":true,"aacp":true,"mic":false,"anc":2,"left":0,"right":100,"case":-1}'
    $parsed = Read-NTPodsEvent $valid
    Assert-PanelTest ($null -ne $parsed -and $parsed.anc -eq 2 -and $parsed.case -eq -1) 'status including unknown/empty/full batteries'
    foreach ($bad in @('[MIC] Debug output', '@NTPODS broken', '@NTPODS {"event":"status"}',
        $valid.Replace('"left":0', '"left":255'), $valid.Replace('"anc":2', '"anc":9'),
        $valid.Replace('"connected":true', '"connected":"true"'),
        $valid.Replace('"right":100', '"right":50.5'), '@NTPODS {"event":"unknown"}',
        '@NTPODS {"event":"ack","cmd":"erase","ok":true}')) {
        Assert-PanelTest ($null -eq (Read-NTPodsEvent $bad)) 'reject malformed or unrelated line'
    }
    $ack = Read-NTPodsEvent '@NTPODS {"event":"ack","cmd":"anc","ok":false,"error":"not connected"}'
    Assert-PanelTest ($null -ne $ack -and -not $ack.ok -and $ack.error -eq 'not connected') 'failure acknowledgement'
    Assert-PanelTest ((Format-NTPodsBattery -1) -eq '--') 'unknown battery'
    Assert-PanelTest ((Format-NTPodsBattery 0) -eq '0%') 'empty battery'
    Write-Output 'Control panel self-test passed (command encoding and response validation; no serial ports opened).'
    return
}

Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing
[System.Windows.Forms.Application]::EnableVisualStyles()

$script:serial = $null
$script:rxText = ''
$script:lastStatus = [DateTime]::MinValue
$script:lastPoll = [DateTime]::MinValue
$script:openedAt = [DateTime]::MinValue
$script:lastState = $null
$script:closing = $false
$script:modeNames = @('Unknown', 'Off', 'Noise cancellation', 'Transparency', 'Adaptive')

$form = New-Object System.Windows.Forms.Form
$form.Text = 'NTPods | Pico 2 W'
$form.ClientSize = New-Object System.Drawing.Size(760, 590)
$form.MinimumSize = New-Object System.Drawing.Size(776, 629)
$form.StartPosition = 'CenterScreen'
$form.BackColor = [System.Drawing.Color]::FromArgb(245, 247, 250)
$form.Font = New-Object System.Drawing.Font('Segoe UI', 10)

function Add-PanelLabel {
    param([string]$Text, [int]$X, [int]$Y, [int]$Width, [int]$Height = 26)
    $label = New-Object System.Windows.Forms.Label
    $label.Text = $Text
    $label.Location = New-Object System.Drawing.Point($X, $Y)
    $label.Size = New-Object System.Drawing.Size($Width, $Height)
    $label.ForeColor = [System.Drawing.Color]::FromArgb(35, 45, 60)
    $form.Controls.Add($label)
    return $label
}
function Add-PanelButton {
    param([string]$Text, [int]$X, [int]$Y, [int]$Width)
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
$subtitle = Add-PanelLabel 'Pico 2 W controls  |  AirPods Pro 3' 26 58 680
$subtitle.ForeColor = [System.Drawing.Color]::FromArgb(95, 108, 125)
$portHint = Add-PanelLabel "Select the dongle's COM port, then connect." 24 94 690
$ports = New-Object System.Windows.Forms.ComboBox
$ports.Location = New-Object System.Drawing.Point(24, 125)
$ports.Size = New-Object System.Drawing.Size(450, 30)
$ports.DropDownStyle = 'DropDownList'
$ports.DisplayMember = 'Display'
$form.Controls.Add($ports)
$refreshButton = Add-PanelButton 'Refresh' 486 121 104
$connectButton = Add-PanelButton 'Connect' 602 121 134

$connectionLabel = Add-PanelLabel 'Dongle disconnected' 24 174 710 25
$connectionLabel.Font = New-Object System.Drawing.Font('Segoe UI', 11, [System.Drawing.FontStyle]::Bold)
$micLabel = Add-PanelLabel 'Microphone: --' 24 204 710 24
$batteryLabel = Add-PanelLabel 'Left  --       Right  --       Case  --' 24 241 710 35
$batteryLabel.Font = New-Object System.Drawing.Font('Segoe UI', 15)
$noiseLabel = Add-PanelLabel 'Noise control: unknown' 24 290 710 27
$script:modeButtons = @()
for ($mode = 1; $mode -le 4; $mode++) {
    $button = Add-PanelButton $script:modeNames[$mode] (24 + ($mode - 1) * 180) 326 172
    $button.Tag = $mode
    $button.Enabled = $false
    $button.Add_Click({ Send-PanelCommand 'anc' ([int]$this.Tag) })
    $script:modeButtons += $button
}
$pairButton = Add-PanelButton 'Pair AirPods' 24 378 172
$reconnectButton = Add-PanelButton 'Reconnect' 204 378 172
$pairButton.Enabled = $false
$reconnectButton.Enabled = $false
$audioButton = Add-PanelButton 'Windows sound settings' 474 378 262
$note = Add-PanelLabel 'Audio works with this window closed. Pairing may briefly interrupt playback.' 24 425 712 28
$note.Font = New-Object System.Drawing.Font('Segoe UI', 9)
$logBox = New-Object System.Windows.Forms.TextBox
$logBox.Location = New-Object System.Drawing.Point(24, 462)
$logBox.Size = New-Object System.Drawing.Size(712, 104)
$logBox.Multiline = $true
$logBox.ReadOnly = $true
$logBox.ScrollBars = 'Vertical'
$logBox.BackColor = [System.Drawing.Color]::White
$logBox.Font = New-Object System.Drawing.Font('Consolas', 9)
$logBox.Anchor = 'Top, Bottom, Left, Right'
$form.Controls.Add($logBox)

function Add-PanelLog([string]$Message) {
    if ($Message.Length -gt 4096) { $Message = $Message.Substring(0, 4096) + ' [truncated]' }
    if ($logBox.TextLength -gt 64000) { $logBox.Text = $logBox.Text.Substring($logBox.TextLength - 32000) }
    $logBox.AppendText(('[{0:HH:mm:ss}] {1}{2}' -f [DateTime]::Now, $Message, [Environment]::NewLine))
}

function Reset-PanelState {
    $script:lastState = $null
    $script:lastStatus = [DateTime]::MinValue
    $batteryLabel.Text = 'Left  --       Right  --       Case  --'
    $noiseLabel.Text = 'Noise control: unknown'
    $micLabel.Text = 'Microphone: --'
    foreach ($button in $script:modeButtons) {
        $button.Enabled = $false
        $button.BackColor = [System.Drawing.Color]::White
    }
    $pairButton.Enabled = $false
    $reconnectButton.Enabled = $false
}

function Close-PanelPort([string]$Reason = 'Disconnected from the control port.') {
    if ($null -ne $script:serial) {
        try { $script:serial.Close() } catch { }
        try { $script:serial.Dispose() } catch { }
        $script:serial = $null
    }
    $script:rxText = ''
    Reset-PanelState
    $connectButton.Text = 'Connect'
    $ports.Enabled = $true
    $refreshButton.Enabled = $true
    $connectionLabel.Text = 'Dongle disconnected'
    if (-not $script:closing) { Add-PanelLog $Reason }
}

function Send-PanelCommand([string]$Command, [int]$Mode = 0) {
    if ($null -eq $script:serial -or -not $script:serial.IsOpen) { return }
    try {
        $script:serial.WriteLine((New-NTPodsCommand $Command $Mode))
        if ($Command -ne 'status') {
            if ($Command -eq 'anc') { Add-PanelLog ("Requested noise control: " + $script:modeNames[$Mode]) }
            else { Add-PanelLog ("Requested: " + $Command) }
        }
    } catch { Close-PanelPort ("USB control write failed: " + $_.Exception.Message) }
}

function Refresh-PanelPorts {
    $ports.Items.Clear()
    $names = @([System.IO.Ports.SerialPort]::GetPortNames() | Sort-Object)
    $devices = @()
    try { $devices = @(Get-CimInstance Win32_SerialPort -ErrorAction Stop) }
    catch { Add-PanelLog 'Port descriptions unavailable; select the COM port shown in Device Manager.' }
    $knownIndex = -1
    $knownCount = 0
    foreach ($name in $names) {
        $device = @($devices | Where-Object { $_.DeviceID -eq $name } | Select-Object -First 1)
        $description = $name
        $known = $false
        if ($device.Count -gt 0) {
            $description = $device[0].Name
            # This firmware uses TinyUSB VID CAFE, Audio+CDC PID 4011. This is
            # only a selection hint, never permission to open a port by itself.
            $known = $device[0].PNPDeviceID -match 'VID_CAFE&PID_4011'
        }
        $display = '{0} - {1}' -f $name, $description
        if ($known) { $display += ' [Pico audio candidate]' }
        $item = [PSCustomObject]@{ Port = $name; Display = $display }
        $index = $ports.Items.Add($item)
        if ($known) { $knownCount++; $knownIndex = $index }
    }
    if ($knownCount -eq 1) { $ports.SelectedIndex = $knownIndex }
    else { $ports.SelectedIndex = -1 }
    if ($names.Count -eq 0) {
        $portHint.Text = 'No COM ports found. Connect the flashed Pico 2 W, then Refresh.'
    } else {
        $portHint.Text = "Select the dongle's COM port, then connect. No port opens automatically."
    }
}

function Apply-PanelStatus($State) {
    $script:lastState = $State
    $script:lastStatus = [DateTime]::UtcNow
    if ($State.connected -and $State.aacp) { $connectionLabel.Text = 'AirPods connected | controls ready' }
    elseif ($State.connected) { $connectionLabel.Text = 'Bluetooth connected | waiting for AirPods controls' }
    else { $connectionLabel.Text = 'Dongle ready | AirPods disconnected' }
    $micLabel.Text = if ($State.mic) { 'Microphone: streaming' } else { 'Microphone: idle' }
    $batteryLabel.Text = 'Left  {0}       Right  {1}       Case  {2}' -f
        (Format-NTPodsBattery $State.left), (Format-NTPodsBattery $State.right), (Format-NTPodsBattery $State.case)
    $noiseLabel.Text = 'Noise control: ' + $script:modeNames[$State.anc]
    foreach ($button in $script:modeButtons) {
        $button.Enabled = $State.connected -and $State.aacp
        $button.BackColor = if ([int]$button.Tag -eq $State.anc) {
            [System.Drawing.Color]::FromArgb(217, 232, 253)
        } else { [System.Drawing.Color]::White }
    }
    $pairButton.Enabled = $true
    $reconnectButton.Enabled = $true
}

$refreshButton.Add_Click({ Refresh-PanelPorts })
$connectButton.Add_Click({
    if ($null -ne $script:serial) { Close-PanelPort; return }
    if ($ports.SelectedIndex -lt 0) { Add-PanelLog 'Choose the Pico audio COM port first.'; return }
    try {
        $selected = $ports.SelectedItem.Port
        $script:serial = New-Object System.IO.Ports.SerialPort($selected, 115200, 'None', 8, 'One')
        $script:serial.Handshake = 'None'
        $script:serial.DtrEnable = $true
        $script:serial.RtsEnable = $false
        $script:serial.Encoding = [System.Text.Encoding]::UTF8
        $script:serial.NewLine = "`n"
        $script:serial.ReadTimeout = 50
        $script:serial.WriteTimeout = 100
        $script:serial.Open()
        $script:rxText = ''
        $script:openedAt = [DateTime]::UtcNow
        $script:lastPoll = [DateTime]::MinValue
        Reset-PanelState
        $connectButton.Text = 'Disconnect'
        $ports.Enabled = $false
        $refreshButton.Enabled = $false
        $connectionLabel.Text = 'USB connected | waiting for firmware status'
        Add-PanelLog ("Opened $selected. Waiting for @NTPODS status.")
    } catch { Close-PanelPort ("Could not open the selected port: " + $_.Exception.Message) }
})
$pairButton.Add_Click({ Send-PanelCommand 'pair' })
$reconnectButton.Add_Click({ Send-PanelCommand 'reconnect' })
$audioButton.Add_Click({
    try { Start-Process 'ms-settings:sound' }
    catch { Add-PanelLog ("Could not open sound settings: " + $_.Exception.Message) }
})

$timer = New-Object System.Windows.Forms.Timer
$timer.Interval = 100
$timer.Add_Tick({
    if ($null -eq $script:serial -or -not $script:serial.IsOpen) { return }
    try {
        # Never use ReadLine here: an incomplete serial line must not block UI.
        if ($script:serial.BytesToRead -gt 0) {
            $script:rxText += $script:serial.ReadExisting()
            if ($script:rxText.Length -gt 65536) {
                $script:rxText = ''
                Add-PanelLog 'Dropped oversized serial input; waiting for the next complete line.'
            }
        }
        $processed = 0
        while (($newline = $script:rxText.IndexOf("`n")) -ge 0 -and $processed -lt 80) {
                $line = $script:rxText.Substring(0, $newline).TrimEnd("`r")
                $script:rxText = $script:rxText.Substring($newline + 1)
                $processed++
                $event = Read-NTPodsEvent $line
                if ($null -ne $event) {
                    if ($event.event -eq 'status') { Apply-PanelStatus $event }
                    elseif ($event.ok) { Add-PanelLog ("Firmware accepted: " + $event.cmd) }
                    else {
                        $reason = 'command rejected'
                        if ($null -ne $event.PSObject.Properties['error']) { $reason = $event.error }
                        Add-PanelLog ('{0}: {1}' -f $event.cmd, $reason)
                    }
                } elseif ($line.Length -gt 0) { Add-PanelLog $line }
        }
        $now = [DateTime]::UtcNow
        if (($now - $script:lastPoll).TotalSeconds -ge 1) {
            $script:lastPoll = $now
            Send-PanelCommand 'status'
        }
        if ($null -ne $script:serial -and ($now - $script:openedAt).TotalSeconds -gt 8 -and
            ($now - $script:lastStatus).TotalSeconds -gt 8) {
            Reset-PanelState
            $connectionLabel.Text = 'No current controller response | check firmware or USB connection'
            $micLabel.Text = 'Controls need the NTPods Pico firmware; stock USBPods provides audio only.'
        }
    } catch { Close-PanelPort ("USB control connection lost: " + $_.Exception.Message) }
})
$form.Add_Shown({ Refresh-PanelPorts; $timer.Start() })
$form.Add_FormClosed({
    $script:closing = $true
    $timer.Stop()
    $timer.Dispose()
    Close-PanelPort
})

Add-PanelLog 'Select the Pico audio port and connect. Audio remains independent of this panel.'
if ($UiSmokeTest) {
    # Build/render the real UI and exercise state changes, without opening a
    # window or touching a serial port. Used by project validation.
    try {
        $state = Read-NTPodsEvent '@NTPODS {"event":"status","connected":true,"aacp":true,"mic":false,"anc":2,"left":85,"right":82,"case":-1}'
        Apply-PanelStatus $state
        if (-not $script:modeButtons[1].Enabled -or $noiseLabel.Text -ne 'Noise control: Noise cancellation' -or
            $batteryLabel.Text -ne 'Left  85%       Right  82%       Case  --') { throw 'Connected UI state failed.' }
        if ($PreviewPath) {
            $form.PerformLayout()
            $bitmap = New-Object System.Drawing.Bitmap($form.ClientSize.Width, $form.ClientSize.Height)
            try {
                $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
                try { $graphics.Clear($form.BackColor) } finally { $graphics.Dispose() }
                # Hidden forms suppress child painting in DrawToBitmap. Render
                # the real child controls directly, without displaying a window.
                foreach ($control in $form.Controls) {
                    $control.DrawToBitmap($bitmap, $control.Bounds)
                }
                $bitmap.Save([System.IO.Path]::GetFullPath($PreviewPath), [System.Drawing.Imaging.ImageFormat]::Png)
            } finally { $bitmap.Dispose() }
        }
        Reset-PanelState
        if ($script:modeButtons[1].Enabled -or $pairButton.Enabled -or $reconnectButton.Enabled -or
            $batteryLabel.Text -ne 'Left  --       Right  --       Case  --') { throw 'Disconnected UI state failed.' }
        Write-Output 'Control panel UI smoke test passed (construction, status and disconnect state; no serial ports opened).'
    } finally { $timer.Dispose(); $form.Dispose() }
    return
}
try { [void]$form.ShowDialog() }
finally {
    $script:closing = $true
    Close-PanelPort
    $form.Dispose()
}
