namespace NTPods.WinUI.Ipc;

/// Freshness remains bounded even if the daemon or its event pipe stops updating.
public static class HeartRateReading
{
    public const long MaximumAgeMs = 5000;

    // Monitoring intent survives a temporary disconnect. Connection state still
    // controls reading visibility, without showing a false OFF switch.
    public static bool MonitoringEnabled(Snapshot snapshot, bool current) =>
        snapshot.HeartRateEnabled ?? (snapshot.Connected && current);

    public static ushort? FreshBpm(Snapshot snapshot, long elapsedMs)
    {
        if (!snapshot.Connected || snapshot.HeartRateEnabled == false ||
            snapshot.HeartRate is not ushort bpm || bpm is < 30 or > 220)
            return null;

        elapsedMs = Math.Max(0, elapsedMs);
        // A new daemon explicitly reports the sensor state and sample age.
        if (snapshot.HeartRateEnabled.HasValue)
        {
            if (snapshot.HeartRateState != "streaming" || snapshot.HeartRateAgeMs < 0 ||
                snapshot.HeartRateAgeMs > MaximumAgeMs ||
                elapsedMs > MaximumAgeMs - snapshot.HeartRateAgeMs)
                return null;
        }
        else if (elapsedMs > MaximumAgeMs)
        {
            // Older daemons can still show live readings, but never indefinitely.
            return null;
        }
        return bpm;
    }
}
