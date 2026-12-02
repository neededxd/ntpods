using System.Text.Json.Serialization;

namespace NTPods.WinUI.Ipc;

/// A complete immutable processing configuration, sent as one command. Wire
/// fields are required so partial messages cannot silently disable an effect.
public sealed record MicrophoneEffectsSettings
{
    [JsonPropertyName("low_cut_hz"), JsonRequired] public int LowCutHz { get; init; }
    [JsonPropertyName("compressor"), JsonRequired] public bool Compressor { get; init; }
    [JsonPropertyName("threshold_db"), JsonRequired] public int ThresholdDb { get; init; } = -18;
    [JsonPropertyName("ratio"), JsonRequired] public int Ratio { get; init; } = 4;
    [JsonPropertyName("isolation"), JsonRequired] public bool Isolation { get; init; }
}

/// Host-confirmed processing settings, independent of playback volume and
/// microphone gain. Saved preferences are never presented as applied readings.
public static class MicrophoneEffects
{
    public static bool IsValid(MicrophoneEffectsSettings? settings) => settings is not null
        && settings.LowCutHz is >= 0 and <= 300
        && settings.ThresholdDb is >= -40 and <= 0
        && settings.Ratio is >= 1 and <= 10;

    public static bool Visible(Snapshot snapshot) => snapshot.ConnectionTransport == "if820";

    public static MicrophoneEffectsSettings? Value(Snapshot snapshot) => Visible(snapshot)
        && IsValid(snapshot.MicEffects) ? snapshot.MicEffects : null;

    public static bool Editable(Snapshot snapshot) => Value(snapshot) is not null && !snapshot.DongleFlashActive;
}
