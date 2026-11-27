namespace NTPods.WinUI.Ipc;

/// Describe local OSC sending without implying that VRChat acknowledged UDP.
public static class HeartRateOscSharing
{
    public static string StatusKey(Snapshot snapshot, long elapsedMs)
    {
        if (!snapshot.HeartRateOscEnabled) return "HeartRateOsc_Disabled";
        if (snapshot.HeartRateEnabled != true) return "HeartRateOsc_WaitingForMonitoring";
        if (snapshot.HeartRateOscState == "error") return "HeartRateOsc_Error";
        if (snapshot.HeartRateOscState == "sending"
            && !snapshot.LinkStale
            && HeartRateReading.FreshBpm(snapshot, elapsedMs).HasValue)
            return "HeartRateOsc_Sending";
        return "HeartRateOsc_WaitingForReading";
    }
}
