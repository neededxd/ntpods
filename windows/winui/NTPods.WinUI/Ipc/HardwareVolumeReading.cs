namespace NTPods.WinUI.Ipc;

/// Presentation of confirmed remote gain; never sends a volume command.
public static class HardwareVolumeReading
{
    public static bool Visible(Snapshot snapshot) => snapshot.ConnectionTransport == "if820";

    public static byte? Raw(Snapshot snapshot) => Visible(snapshot) && snapshot.Connected
        && snapshot.HardwareVolume is byte value && value <= 127 ? value : null;

    public static int Percent(byte raw) => (raw * 100 + 63) / 127;

    public static string StatusKey(Snapshot snapshot) => Raw(snapshot) is null
        ? "HardwareVolume_Unavailable" : snapshot.HardwareVolumeSync switch
        {
            "active" => "HardwareVolume_Synchronized",
            "legacy" or "unsupported" => "HardwareVolume_Separate",
            "probing" or "setting" or "enabling" or "disabling" => "HardwareVolume_Synchronizing",
            _ => "HardwareVolume_SyncUnavailable",
        };
}
