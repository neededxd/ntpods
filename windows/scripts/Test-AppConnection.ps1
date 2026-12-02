# Exercise the app's real IPC contract. No driver, USB or Bluetooth port is opened.
[CmdletBinding()]
param([ValidateRange(1,120)][int]$Seconds=12,[string]$CommandsPath,[string]$OutputPath)
$ErrorActionPreference='Stop'
$events=[IO.Pipes.NamedPipeClientStream]::new('.','NTPods-events',[IO.Pipes.PipeDirection]::In,[IO.Pipes.PipeOptions]::Asynchronous)
$commands=[IO.Pipes.NamedPipeClientStream]::new('.','NTPods-cmds',[IO.Pipes.PipeDirection]::Out,[IO.Pipes.PipeOptions]::Asynchronous)
$observed=[Collections.Generic.List[object]]::new()
$reader=$null;$writer=$null
try {
    $events.Connect(5000);$commands.Connect(5000)
    $reader=[IO.StreamReader]::new($events,[Text.UTF8Encoding]::new($false))
    $writer=[IO.StreamWriter]::new($commands,[Text.UTF8Encoding]::new($false));$writer.AutoFlush=$true
    $writer.WriteLine('{"cmd":"hello","kind":"app"}')
    if ($CommandsPath) {
        foreach ($line in Get-Content -LiteralPath $CommandsPath -Encoding UTF8) {
            if ([string]::IsNullOrWhiteSpace($line)) {continue}
            $null=$line | ConvertFrom-Json
            $writer.WriteLine($line)
        }
    }
    $writer.WriteLine('{"cmd":"get_state"}')
    $deadline=[DateTime]::UtcNow.AddSeconds($Seconds)
    $pending=$reader.ReadLineAsync()
    while ([DateTime]::UtcNow -lt $deadline) {
        if (-not $pending.Wait(500)) {continue}
        $line=$pending.Result
        if ($null -eq $line) {break}
        $message=$line | ConvertFrom-Json
        if ($message.event -eq 'state') {
            # No serial number, raw health sample or recording is saved by this check.
            $summary=[ordered]@{
                utc=[DateTime]::UtcNow.ToString('o');connected=$message.connected
                transport=$message.connection_transport;status=$message.transport_status
                if820_available=$message.if820_available;auto_connect=$message.auto_connect;pairing=$message.pairing
                dongle_flash_active=$message.dongle_flash_active;dongle_flash_ready=$message.dongle_flash_ready
                left=$message.battery.left;right=$message.battery.right;case=$message.battery.case
                anc=$message.anc;mic_available=$message.mic_available;mic_recording=$message.mic_recording
                mic_gain_db=$message.mic_gain_db;mic_effects=$message.mic_effects
                model=$message.model;firmware=$message.firmware
                conversational_awareness=$message.conversational_awareness;adaptive_volume=$message.adaptive_volume
                allow_off=$message.allow_off;volume=$message.volume;muted=$message.muted
                hardware_volume=$message.hardware_volume;hardware_volume_sync=$message.hardware_volume_sync
                heart_rate_enabled=$message.heart_rate_enabled;heart_rate_state=$message.heart_rate_state
                heart_rate_osc_enabled=$message.heart_rate_osc_enabled;heart_rate_osc_state=$message.heart_rate_osc_state
                heart_rate_fresh=($null -ne $message.heart_rate -and $message.heart_rate -ge 30 -and $message.heart_rate -le 220 -and $message.heart_rate_age_ms -ge 0 -and $message.heart_rate_age_ms -le 5000)
                multipoint_count=@($message.multipoint).Count
            }
            $observed.Add([pscustomobject]$summary)
        } elseif ($message.event -eq 'overlay') { Write-Host ('Overlay: '+$message.title+' '+$message.body) }
        $pending=$reader.ReadLineAsync()
    }
    if ($OutputPath) { $observed.ToArray() | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $OutputPath -Encoding UTF8 }
    if ($observed.Count -eq 0) {throw 'No app status received.'}
    $observed[$observed.Count-1] | ConvertTo-Json -Depth 6
} finally {
    if($writer){$writer.Dispose()};if($reader){$reader.Dispose()}
    $commands.Dispose();$events.Dispose()
}
