namespace NTPods.WinUI.Ipc;

/// Host-confirmed microphone gain, independent of playback volume. A compatible
/// live host can accept it even while the AirPods themselves are disconnected.
public static class MicrophoneGain
{
    public const int MinimumDb = 0;
    public const int MaximumDb = 24;

    public static bool Visible(Snapshot snapshot) => snapshot.ConnectionTransport == "if820";

    public static int? Value(Snapshot snapshot) => Visible(snapshot)
        && snapshot.MicGainDb is int db && db is >= MinimumDb and <= MaximumDb ? db : null;

    public static bool Editable(Snapshot snapshot) => Value(snapshot).HasValue && !snapshot.DongleFlashActive;

    public static string Format(int db) => db > 0 ? $"+{db} dB" : "0 dB";
}
