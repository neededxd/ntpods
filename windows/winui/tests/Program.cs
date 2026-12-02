using NTPods.WinUI.Ipc;
using NTPods.WinUI.Services;

try
{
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
Require(legacy.MicGainDb is null && !MicrophoneGain.Visible(legacy) && !MicrophoneGain.Editable(legacy),
    "Older snapshots fabricated a microphone gain setting.");
var micGain = ((DaemonEvent.State)Wire.ParseEvent("""{"event":"state","connection_transport":"if820","connected":true,"volume":50,"mic_gain_db":6}""")!).Snapshot;
Require(MicrophoneGain.Visible(micGain) && MicrophoneGain.Value(micGain) == 6
    && MicrophoneGain.Editable(micGain) && micGain.Volume == 50,
    "Microphone gain was lost or confused with playback volume.");
micGain.Connected = false;
Require(MicrophoneGain.Editable(micGain), "Disconnected AirPods prevented saving supported microphone gain.");
foreach (int db in new[] { 0, 12, 24 })
{
    micGain.MicGainDb = db;
    Require(MicrophoneGain.Value(micGain) == db && MicrophoneGain.Editable(micGain),
        "Valid microphone gain was rejected.");
    Require(Wire.ToLine(new SetMicGainCmd { Db = db }) == $"{{\"cmd\":\"set_mic_gain\",\"db\":{db}}}\n",
        "Microphone gain command wire contract changed.");
}
Require(MicrophoneGain.Format(0) == "0 dB" && MicrophoneGain.Format(6) == "+6 dB",
    "Unity/boost gain labels are ambiguous.");
foreach (int? db in new int?[] { null, -1, 25, int.MaxValue })
{
    micGain.MicGainDb = db;
    Require(MicrophoneGain.Value(micGain) is null && !MicrophoneGain.Editable(micGain),
        "Unknown or invalid gain was presented as editable.");
}
micGain.MicGainDb = 6;
micGain.DongleFlashActive = true;
Require(!MicrophoneGain.Editable(micGain), "Microphone gain remained actionable during firmware flashing.");
micGain.DongleFlashActive = false;
micGain.ConnectionTransport = "windows";
Require(!MicrophoneGain.Visible(micGain) && MicrophoneGain.Value(micGain) is null,
    "IF820 microphone gain remained available after changing transport.");
Require(legacy.MicEffects is null && !MicrophoneEffects.Visible(legacy) && !MicrophoneEffects.Editable(legacy),
    "Older snapshots fabricated microphone effects.");
var effectDefaults = new MicrophoneEffectsSettings();
Require(effectDefaults == new MicrophoneEffectsSettings { LowCutHz = 0, Compressor = false,
    ThresholdDb = -18, Ratio = 4, Isolation = false }, "Default microphone effects are not bypassed.");
var effects = ((DaemonEvent.State)Wire.ParseEvent("""{"event":"state","connection_transport":"if820","connected":true,"volume":50,"mic_gain_db":6,"mic_effects":{"low_cut_hz":90,"compressor":true,"threshold_db":-24,"ratio":3,"isolation":true}}""")!).Snapshot;
var activeEffects = new MicrophoneEffectsSettings { LowCutHz = 90, Compressor = true, ThresholdDb = -24, Ratio = 3, Isolation = true };
Require(MicrophoneEffects.Value(effects) == activeEffects && MicrophoneEffects.Editable(effects)
    && effects.Volume == 50 && effects.MicGainDb == 6, "Microphone effects changed unrelated volume/gain state.");
Require(Wire.ToLine(new SetMicEffectsCmd { MicEffects = activeEffects }) ==
    "{\"cmd\":\"set_mic_effects\",\"mic_effects\":{\"low_cut_hz\":90,\"compressor\":true,\"threshold_db\":-24,\"ratio\":3,\"isolation\":true}}\n",
    "Atomic microphone effects command wire contract changed.");
var editedEffects = activeEffects with { LowCutHz = 150 };
Require(activeEffects.LowCutHz == 90 && editedEffects.LowCutHz == 150 && editedEffects.Compressor
    && editedEffects.ThresholdDb == -24 && editedEffects.Ratio == 3 && editedEffects.Isolation,
    "Editing one effect mutated confirmed settings or reset another effect.");
effects.Connected = false;
Require(MicrophoneEffects.Editable(effects), "Disconnected AirPods prevented editing a compatible live host.");
foreach (var validEffects in new[] { effectDefaults, activeEffects,
    effectDefaults with { LowCutHz = 300, ThresholdDb = -40, Ratio = 10 },
    effectDefaults with { ThresholdDb = 0, Ratio = 1 } })
{
    effects.MicEffects = validEffects;
    Require(MicrophoneEffects.Value(effects) == validEffects && MicrophoneEffects.Editable(effects),
        "Valid microphone effect limits were rejected.");
}
foreach (var invalidEffects in new MicrophoneEffectsSettings?[] { null,
    activeEffects with { LowCutHz = -1 }, activeEffects with { LowCutHz = 301 },
    activeEffects with { ThresholdDb = -41 }, activeEffects with { ThresholdDb = 1 },
    activeEffects with { Ratio = 0 }, activeEffects with { Ratio = 11 } })
{
    effects.MicEffects = invalidEffects;
    Require(MicrophoneEffects.Value(effects) is null && !MicrophoneEffects.Editable(effects),
        "Invalid microphone effects became editable.");
}
foreach (var malformed in new[] {
    """{"event":"state","mic_effects":{}}""",
    """{"event":"state","mic_effects":{"low_cut_hz":90,"compressor":true,"threshold_db":-24,"ratio":3}}""",
    """{"event":"state","mic_effects":{"low_cut_hz":90.5,"compressor":true,"threshold_db":-24,"ratio":3,"isolation":true}}""",
    """{"event":"state","mic_effects":{"low_cut_hz":90,"compressor":1,"threshold_db":-24,"ratio":3,"isolation":true}}""" })
    Require(Wire.ParseEvent(malformed) is null, "Incomplete or mistyped effect settings were silently accepted.");
effects.MicEffects = activeEffects;
effects.DongleFlashActive = true;
Require(!MicrophoneEffects.Editable(effects), "Microphone effects remained actionable during firmware flashing.");
effects.DongleFlashActive = false;
effects.ConnectionTransport = "windows";
Require(!MicrophoneEffects.Visible(effects) && MicrophoneEffects.Value(effects) is null,
    "IF820 effects remained available after changing transport.");
Require(HeartRateReading.MonitoringEnabled(legacy, true), "Legacy connected switch state was lost.");
Require(HeartRateReading.FreshBpm(legacy, 4999) == 82 && HeartRateReading.FreshBpm(legacy, 5001) is null,
    "Legacy compatibility lost bounded freshness.");
Require(ConnectionPreferences.Normalize("if820") == "if820" && ConnectionPreferences.Normalize("windows") == "windows",
    "Valid preference rejected.");
Require(ConnectionPreferences.Normalize("auto") == "auto" && ConnectionPreferences.Normalize("--bad") == "auto"
    && ConnectionPreferences.Normalize(null) == "auto", "Invalid preference did not default safely.");
Require(Wire.ToLine(new SetHeartRateCmd { On = true }).Trim() == "{\"cmd\":\"set_heart_rate\",\"on\":true}",
    "Existing daemon command contract changed.");
Require(Wire.ToLine(new PairAirPodsCmd()) == "{\"cmd\":\"pair_air_pods\",\"new_device\":false}\n",
    "Re-pairing must retain the current device by default.");
Require(Wire.ToLine(new PairAirPodsCmd { NewDevice = true }) == "{\"cmd\":\"pair_air_pods\",\"new_device\":true}\n",
    "Pairing a different device must request discovery explicitly.");
Require(Wire.ToLine(new SetAutoConnectCmd { On = false }) == "{\"cmd\":\"set_auto_connect\",\"on\":false}\n",
    "Auto-connect command contract changed.");
Require(legacy.AutoConnect && !legacy.If820Available && !legacy.Pairing, "Legacy connection-management defaults changed.");
var managing = ((DaemonEvent.State)Wire.ParseEvent("""{"event":"state","auto_connect":false,"if820_available":true,"pairing":true}""")!).Snapshot;
Require(!managing.AutoConnect && managing.If820Available && managing.Pairing, "Connection management snapshot contract changed.");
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
// Exercise incremental reads against real files without touching installed logs.
var testDirectory = Path.Combine(Path.GetTempPath(), "ntpods-log-tail-" + Guid.NewGuid().ToString("N"));
Directory.CreateDirectory(testDirectory);
try
{
    var logPath = Path.Combine(testDirectory, "test.log");
    var tail = new DiagnosticLogTail(logPath);
    Require((await tail.ReadAsync(default)).Count == 0, "Missing logs must be harmless.");
    await File.WriteAllTextAsync(logPath, "first\npartial", new System.Text.UTF8Encoding(false));
    Require((await tail.ReadAsync(default)).SequenceEqual(new[] { "first" }), "Initial log read lost framing.");
    await File.AppendAllTextAsync(logPath, " line\n", new System.Text.UTF8Encoding(false));
    Require((await tail.ReadAsync(default)).SequenceEqual(new[] { "partial line" }), "Split log line was not joined.");
    byte[] heart = System.Text.Encoding.UTF8.GetBytes("♥\n");
    await using (var file = new FileStream(logPath, FileMode.Append)) await file.WriteAsync(heart.AsMemory(0, 1));
    Require((await tail.ReadAsync(default)).Count == 0, "Partial UTF-8 must wait for its remaining bytes.");
    await using (var file = new FileStream(logPath, FileMode.Append)) await file.WriteAsync(heart.AsMemory(1));
    Require((await tail.ReadAsync(default)).SequenceEqual(new[] { "♥" }), "UTF-8 split corrupted a log character.");
    await tail.SkipExistingAsync(default);
    Require((await tail.ReadAsync(default)).Count == 0, "Clear view replayed old logs.");
    await File.WriteAllTextAsync(logPath, "new\n", new System.Text.UTF8Encoding(false));
    Require((await tail.ReadAsync(default)).SequenceEqual(new[] { "new" }), "Truncated log did not resume.");
    await File.WriteAllTextAsync(logPath, "replacement after rapid truncate and regrow\n", new System.Text.UTF8Encoding(false));
    Require((await tail.ReadAsync(default)).SequenceEqual(new[] { "replacement after rapid truncate and regrow" }), "Rewritten log retained an old offset.");
    await File.WriteAllTextAsync(logPath, new string('x', 100_000) + "\nlast\n", new System.Text.UTF8Encoding(false));
    var bounded = await tail.ReadAsync(default);
    Require(bounded.SequenceEqual(new[] { "last" }), "Large log tail retained an oversized partial line.");
    var buffer = new DiagnosticLogBuffer();
    buffer.Add("test", Enumerable.Repeat(new string('x', 4096), 3000));
    Require(buffer.Count <= DiagnosticLogBuffer.MaxLines && buffer.ToString().Length <= DiagnosticLogBuffer.MaxCharacters,
        "Debug history grew beyond its bounds.");
    buffer.Clear();
    Require(buffer.Count == 0 && buffer.ToString() == "", "Clear view retained displayed log data.");
    using var cancelled = new CancellationTokenSource();
    cancelled.Cancel();
    try { await tail.ReadAsync(cancelled.Token); throw new Exception("Cancelled log read continued."); }
    catch (OperationCanceledException) { }
}
finally { File.Delete(Path.Combine(testDirectory, "test.log")); Directory.Delete(testDirectory); }
Require(Wire.ToLine(new BeginDongleFlashCmd()) == "{\"cmd\":\"begin_dongle_flash\"}\n", "Flash lease command changed.");
Require(Wire.ToLine(new EndDongleFlashCmd { Resume = false }) == "{\"cmd\":\"end_dongle_flash\",\"resume\":false}\n", "Flash lease release changed.");
Require(!legacy.DongleFlashReady, "An older daemon falsely reported flash readiness.");
await FirmwareTests.RunAsync();
if (args is ["--verify-firmware-bundle", var archivePath, var manifestPath])
    FirmwareTests.VerifyBundle(archivePath, manifestPath);
Console.WriteLine("WinUI IPC, firmware bundle/protocol, connection management, bounded log tails, hardware volume, microphone gain/effects, heart rate, VRChat sharing and instance IPC: PASS");
}
catch (Exception ex)
{
    // A test failure must report normally to the caller, not invoke Windows
    // unhandled-exception reporting or leave a modal application-error dialog.
    Console.Error.WriteLine("NTPods contract tests failed: " + ex);
    Environment.ExitCode = 1;
}
