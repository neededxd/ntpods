using NTPods.WinUI.Ipc;
using NTPods.WinUI.Services;

static void Require(bool condition, string message)
{
    if (!condition) throw new Exception(message);
}

const string line = """
{"event":"state","connected":true,"connection_transport":"if820","transport_status":"Connected through IF820","heart_rate":81,"heart_rate_enabled":true,"heart_rate_state":"streaming","heart_rate_age_ms":250,"battery":{"left":91,"right":97,"case":null}}
""";
var parsed = Wire.ParseEvent(line) as DaemonEvent.State;
Require(parsed is not null, "Integrated daemon snapshot rejected.");
var snapshot = parsed!.Snapshot;
Require(snapshot.ConnectionTransport == "if820" && snapshot.TransportStatus == "Connected through IF820",
    "Transport status lost across IPC.");
Require(snapshot.Battery.Left == 91 && snapshot.Battery.Right == 97 && snapshot.Battery.Case is null,
    "Known and unknown battery values were confused.");
Require(snapshot.HeartRateEnabled == true, "Monitoring intent lost across IPC.");
Require(HeartRateReading.FreshBpm(snapshot, 0) == 81, "Fresh live reading rejected.");
Require(HeartRateReading.FreshBpm(snapshot, 4750) == 81, "Reading expired too early.");
Require(HeartRateReading.FreshBpm(snapshot, 4751) is null, "Quiet pipe kept stale BPM.");
Require(HeartRateReading.FreshBpm(snapshot, long.MaxValue) is null, "Elapsed-time overflow kept stale BPM.");
snapshot.Connected = false;
Require(HeartRateReading.FreshBpm(snapshot, 0) is null, "Disconnect retained BPM.");
Require(HeartRateReading.MonitoringEnabled(snapshot, false),
    "Temporary disconnect falsely turned the monitoring switch off.");
snapshot.Connected = true;
Require(HeartRateReading.MonitoringEnabled(snapshot, true),
    "Reconnect lost the existing monitoring intent.");
snapshot.HeartRateEnabled = false;
Require(HeartRateReading.FreshBpm(snapshot, 0) is null, "Disabled sensor retained BPM.");
Require(!HeartRateReading.MonitoringEnabled(snapshot, true), "Explicit stop did not turn the switch off.");
snapshot.HeartRateEnabled = true;
foreach (var state in new[] { "warming_up", "connecting", "unavailable", "error", "disabled", "" })
{
    snapshot.HeartRateState = state;
    Require(HeartRateReading.FreshBpm(snapshot, 0) is null, $"Non-streaming state {state} displayed BPM.");
}
snapshot.HeartRateState = "streaming";
snapshot.HeartRateAgeMs = -1;
Require(HeartRateReading.FreshBpm(snapshot, 0) is null, "Unknown age displayed BPM.");
snapshot.HeartRateAgeMs = 5001;
Require(HeartRateReading.FreshBpm(snapshot, 0) is null, "Stale daemon sample displayed BPM.");
snapshot.HeartRateAgeMs = 0;
foreach (ushort bad in new ushort[] { 0, 29, 221, ushort.MaxValue })
{
    snapshot.HeartRate = bad;
    Require(HeartRateReading.FreshBpm(snapshot, 0) is null, "Out-of-range BPM accepted.");
}
var legacy = ((DaemonEvent.State)Wire.ParseEvent("""{"event":"state","connected":true,"heart_rate":82}""")!).Snapshot;
Require(legacy.HeartRateEnabled is null && legacy.ConnectionTransport == "windows", "Legacy defaults changed.");
Require(!legacy.HeartRateOscEnabled && legacy.HeartRateOscState == "disabled"
    && HeartRateOscSharing.StatusKey(legacy, 0) == "HeartRateOsc_Disabled",
    "Legacy snapshot enabled VRChat sharing.");
var osc = ((DaemonEvent.State)Wire.ParseEvent("""{"event":"state","connected":true,"heart_rate":112,"heart_rate_enabled":true,"heart_rate_state":"streaming","heart_rate_age_ms":250,"heart_rate_osc_enabled":true,"heart_rate_osc_state":"sending"}""")!).Snapshot;
Require(osc.HeartRateOscEnabled && osc.HeartRateOscState == "sending"
    && HeartRateOscSharing.StatusKey(osc, 0) == "HeartRateOsc_Sending",
    "OSC sharing state lost across IPC.");
Require(HeartRateOscSharing.StatusKey(osc, 4751) == "HeartRateOsc_WaitingForReading",
    "Quiet event pipe retained a live OSC sending indicator.");
osc.LinkStale = true;
Require(HeartRateOscSharing.StatusKey(osc, 0) == "HeartRateOsc_WaitingForReading",
    "Stale connection retained a live OSC sending indicator.");
osc.LinkStale = false;
osc.Connected = false;
Require(HeartRateOscSharing.StatusKey(osc, 0) == "HeartRateOsc_WaitingForReading",
    "Disconnected AirPods retained a live OSC sending indicator.");
osc.Connected = true;
osc.HeartRateEnabled = false;
Require(HeartRateOscSharing.StatusKey(osc, 0) == "HeartRateOsc_WaitingForMonitoring",
    "Sharing toggle silently assumed heart-rate monitoring was enabled.");
osc.HeartRateEnabled = true;
osc.HeartRateOscState = "error";
Require(HeartRateOscSharing.StatusKey(osc, 0) == "HeartRateOsc_Error", "OSC error status hidden.");
foreach (string state in new[] { "waiting_for_reading", "unknown", "" })
{
    osc.HeartRateOscState = state;
    Require(HeartRateOscSharing.StatusKey(osc, 0) == "HeartRateOsc_WaitingForReading",
        "Unknown or waiting OSC status claimed live sending.");
}
osc.HeartRateOscEnabled = false;
osc.HeartRateOscState = "sending";
Require(HeartRateOscSharing.StatusKey(osc, 0) == "HeartRateOsc_Disabled", "Disabled sharing claimed live sending.");
Require(legacy.HardwareVolume is null && legacy.HardwareVolumeSync == "" && !HardwareVolumeReading.Visible(legacy),
    "Older snapshots fabricated a hardware volume reading.");
var hardware = ((DaemonEvent.State)Wire.ParseEvent("""{"event":"state","connected":true,"connection_transport":"if820","volume":25,"hardware_volume":70,"hardware_volume_sync":"active"}""")!).Snapshot;
Require(HardwareVolumeReading.Visible(hardware) && HardwareVolumeReading.Raw(hardware) == 70
    && HardwareVolumeReading.Percent(70) == 55 && hardware.Volume == 25,
    "Hardware volume was confused with the separate Windows percentage.");
Require(HardwareVolumeReading.StatusKey(hardware) == "HardwareVolume_Synchronized", "Active sync status lost.");
hardware.HardwareVolume = 0;
Require(HardwareVolumeReading.Raw(hardware) == 0 && HardwareVolumeReading.Percent(0) == 0,
    "Confirmed zero volume was treated as unknown.");
hardware.HardwareVolume = 127;
Require(HardwareVolumeReading.Raw(hardware) == 127 && HardwareVolumeReading.Percent(127) == 100,
    "Full remote scale did not display as100%.");
hardware.HardwareVolume = 128;
Require(HardwareVolumeReading.Raw(hardware) is null, "Invalid AVRCP value displayed.");
hardware.HardwareVolume = 70; hardware.HardwareVolumeSync = "legacy";
Require(HardwareVolumeReading.StatusKey(hardware) == "HardwareVolume_Separate", "Legacy gain mislabelled synchronized.");
hardware.Connected = false;
Require(HardwareVolumeReading.Raw(hardware) is null, "Disconnect retained a hardware reading.");
hardware.Connected = true; hardware.ConnectionTransport = "windows";
Require(!HardwareVolumeReading.Visible(hardware) && HardwareVolumeReading.Raw(hardware) is null,
    "IF820 hardware viewer remained visible after transport changed.");
Require(HeartRateReading.MonitoringEnabled(legacy, true), "Legacy connected switch state was lost.");
Require(HeartRateReading.FreshBpm(legacy, 4999) == 82 && HeartRateReading.FreshBpm(legacy, 5001) is null,
    "Legacy compatibility lost bounded freshness.");
Require(ConnectionPreferences.Normalize("if820") == "if820" && ConnectionPreferences.Normalize("windows") == "windows",
    "Valid preference rejected.");
Require(ConnectionPreferences.Normalize("auto") == "auto" && ConnectionPreferences.Normalize("--bad") == "auto"
    && ConnectionPreferences.Normalize(null) == "auto", "Invalid preference did not default safely.");
Require(Wire.ToLine(new SetHeartRateCmd { On = true }).Trim() == "{\"cmd\":\"set_heart_rate\",\"on\":true}",
    "Existing daemon command contract changed.");
Require(Wire.ToLine(new SetHeartRateOscCmd { On = true }) == "{\"cmd\":\"set_heart_rate_osc\",\"on\":true}\n"
    && Wire.ToLine(new SetHeartRateOscCmd { On = false }) == "{\"cmd\":\"set_heart_rate_osc\",\"on\":false}\n",
    "VRChat sharing command contract changed.");
if (OperatingSystem.IsWindows())
{
    string scope = Guid.NewGuid().ToString("N");
    using var shown = new ManualResetEventSlim();
    using (var first = new AppInstanceGuard(scope))
    {
        Require(first.TryOwn(), "First app did not acquire its instance guard.");
        first.WatchShow(() => shown.Set());
        Task.Run(() =>
        {
            using var duplicate = new AppInstanceGuard(scope);
            Require(!duplicate.TryOwn(), "Duplicate app acquired the existing guard.");
            duplicate.RequestShow();
        }).GetAwaiter().GetResult();
        Require(shown.Wait(TimeSpan.FromSeconds(3)), "Duplicate show request did not reach the owner.");
    }
    using var afterExit = new AppInstanceGuard(scope);
    Require(afterExit.TryOwn(), "Instance guard was not released on exit.");
}
Console.WriteLine("WinUI IPC, hardware volume viewer, preference, bounded heart-rate freshness, VRChat sharing and instance IPC: PASS");
