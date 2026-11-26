namespace NTPods.WinUI.Ipc;

/// The persisted preference is also the daemon's strict --transport argument.
public static class ConnectionPreferences
{
    public static string Normalize(string? value) => value switch
    {
        "if820" => "if820",
        "windows" => "windows",
        _ => "auto",
    };
}
