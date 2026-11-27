using System.Diagnostics;
using System.Text;
using System.Text.Json;

namespace NTPods.WinUI.Services;

public sealed record DongleSetupTarget(string Serial, string Mode, string Label, bool CanFlash, string Reason, JsonElement Payload)
{
    public override string ToString() => $"{Label} — {Serial} ({Mode})";
}
public sealed record DongleSetupInspection(IReadOnlyList<DongleSetupTarget> Targets, string Message);
public sealed record DongleSetupProgress(string Phase, string Message, long CompletedBytes, long TotalBytes);
public sealed record DongleSetupResult(bool Success, string Message, string? BackupPath);

/// Strict bounded NDJSON consumer. Protocol errors do not terminate a helper
/// that might already be programming hardware: output continues to be drained.
public sealed class DongleSetupProtocol(FirmwareBundleManifest manifest)
{
    public DongleSetupInspection? Inspection { get; private set; }
    public DongleSetupResult? Result { get; private set; }
    public string? Error { get; private set; }
    public DongleSetupProgress? Accept(string line)
    {
        if (string.IsNullOrWhiteSpace(line)) return null;
        try
        {
            if (line.Length > 65536 || Result is not null) throw new InvalidDataException("Invalid setup output ordering or size.");
            using var document = JsonDocument.Parse(line);
            var root = document.RootElement;
            switch (root.GetProperty("event").GetString())
            {
                case "inspection":
                    if (Inspection is not null) throw new InvalidDataException("Duplicate setup inspection.");
                    var firmware = root.GetProperty("firmware");
                    if (firmware.GetProperty("version").GetString() != manifest.Version
                        || firmware.GetProperty("board").GetString() != manifest.Board
                        || !string.Equals(firmware.GetProperty("sha256").GetString(), manifest.Firmware.Sha256, StringComparison.OrdinalIgnoreCase)
                        || firmware.GetProperty("bytes").GetInt64() != manifest.Firmware.Bytes)
                        throw new InvalidDataException("Helper firmware does not match the embedded firmware.");
                    var targets = new List<DongleSetupTarget>();
                    var serials = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
                    foreach (var target in root.GetProperty("targets").EnumerateArray())
                    {
                        string serial = target.GetProperty("serial").GetString() ?? "";
                        string mode = target.GetProperty("mode").GetString() ?? "";
                        if (serial.Length is 0 or > 128 || !serials.Add(serial) || mode is not ("ntpods" or "factory" or "bootloader"))
                            throw new InvalidDataException("Invalid or ambiguous dongle identity.");
                        targets.Add(new(serial, mode, Text(target, "label"), target.GetProperty("can_flash").GetBoolean(), Text(target, "reason"), target.Clone()));
                        if (targets.Count > 32) throw new InvalidDataException("Too many setup targets.");
                    }
                    Inspection = new(targets, Text(root, "message"));
                    return null;
                case "progress":
                    long completed = root.TryGetProperty("completed_bytes", out var c) ? c.GetInt64() : 0;
                    long total = root.TryGetProperty("total_bytes", out var t) ? t.GetInt64() : 0;
                    if (completed < 0 || total < 0 || (total > 0 && completed > total))
                        throw new InvalidDataException("Invalid setup progress.");
                    return new(Text(root, "phase"), Text(root, "message"), completed, total);
                case "result":
                    Result = new(root.GetProperty("success").GetBoolean(), Text(root, "message"),
                        root.TryGetProperty("backup_path", out var backup) ? backup.GetString() : null);
                    return null;
                default: throw new InvalidDataException("Unrecognized setup event.");
            }
        }
        catch (Exception ex) when (ex is JsonException or InvalidDataException or InvalidOperationException or KeyNotFoundException or FormatException or OverflowException)
        {
            Error ??= ex.Message;
            return null;
        }
    }
    public void Fail(string message) => Error ??= message;
    public DongleSetupResult Finish(int exitCode, string stderr)
    {
        if (Error is not null) return new(false, "Setup output could not be verified: " + Error, Result?.BackupPath);
        if (exitCode != 0) return new(false, Result?.Message ?? (string.IsNullOrWhiteSpace(stderr) ? $"Setup exited with code {exitCode}." : stderr), Result?.BackupPath);
        return Result ?? new(false, "Setup exited without a verified result.", null);
    }
    private static string Text(JsonElement element, string name)
        => element.TryGetProperty(name, out var value) ? value.GetString() ?? "" : "";
}

public static class DongleSetupHelper
{
    public static async Task<DongleSetupInspection> InspectAsync(PreparedFirmwareBundle bundle)
    {
        var (protocol, code, stderr) = await RunAsync(bundle, ["inspect"], null).ConfigureAwait(false);
        if (protocol.Error is not null || code != 0 || protocol.Inspection is null || protocol.Result?.Success == false)
            throw new InvalidDataException(protocol.Error ?? protocol.Result?.Message ?? (stderr.Length > 0 ? stderr : "Dongle inspection did not complete."));
        return protocol.Inspection;
    }
    public static async Task<DongleSetupResult> FlashAsync(PreparedFirmwareBundle bundle, DongleSetupTarget target, Action<DongleSetupProgress> progress)
    {
        // Keep transient selection outside the immutable, hash-checked payload.
        string runs = Path.Combine(Path.GetDirectoryName(bundle.Directory)!, "runs");
        Directory.CreateDirectory(runs);
        if ((File.GetAttributes(runs) & FileAttributes.ReparsePoint) != 0)
            throw new InvalidDataException("The setup run folder cannot be a link.");
        string selection = Path.Combine(runs, Guid.NewGuid().ToString("N") + ".json");
        try
        {
            await File.WriteAllTextAsync(selection, target.Payload.GetRawText(), new UTF8Encoding(false)).ConfigureAwait(false);
            var (protocol, code, stderr) = await RunAsync(bundle, ["flash", "--target-json", selection, "--sha256", bundle.Manifest.Firmware.Sha256], progress).ConfigureAwait(false);
            return protocol.Finish(code, stderr);
        }
        finally { if (File.Exists(selection)) File.Delete(selection); }
    }

    private static async Task<(DongleSetupProtocol Protocol, int ExitCode, string Stderr)> RunAsync(
        PreparedFirmwareBundle bundle, string[] arguments, Action<DongleSetupProgress>? progress)
    {
        var info = new ProcessStartInfo(Path.Combine(bundle.Directory, FirmwareBundle.HelperName))
        {
            WorkingDirectory = bundle.Directory, UseShellExecute = false, CreateNoWindow = true,
            WindowStyle = ProcessWindowStyle.Hidden, RedirectStandardOutput = true, RedirectStandardError = true,
            StandardOutputEncoding = Encoding.UTF8, StandardErrorEncoding = Encoding.UTF8,
        };
        foreach (var arg in arguments) info.ArgumentList.Add(arg);
        using var process = Process.Start(info) ?? throw new IOException("Could not start offline dongle setup.");
        var protocol = new DongleSetupProtocol(bundle.Manifest);
        var errors = new StringBuilder();
        var stdout = DrainLinesAsync(process.StandardOutput, line =>
        {
            var update = protocol.Accept(line);
            if (update is not null) progress?.Invoke(update);
        }, () => protocol.Fail("A setup output line exceeded its size limit."));
        var stderr = DrainLinesAsync(process.StandardError, line =>
        {
            errors.AppendLine(line);
            if (errors.Length > 8192) errors.Remove(0, errors.Length - 8192);
        }, () => { });
        // Never cancel/kill a programmer midway. Even a broken protocol is
        // drained until the child exits; only then may maintenance be released.
        await process.WaitForExitAsync().ConfigureAwait(false);
        await Task.WhenAll(stdout, stderr).ConfigureAwait(false);
        return (protocol, process.ExitCode, errors.ToString());
    }

    public static async Task DrainLinesAsync(TextReader reader, Action<string> line, Action oversized)
    {
        var buffer = new char[4096];
        var pending = new StringBuilder();
        bool discard = false;
        int count;
        while ((count = await reader.ReadAsync(buffer.AsMemory()).ConfigureAwait(false)) > 0)
        {
            for (int i = 0; i < count; ++i)
            {
                char ch = buffer[i];
                if (ch == '\n')
                {
                    if (!discard) line(pending.ToString().TrimEnd('\r'));
                    pending.Clear(); discard = false;
                }
                else if (!discard)
                {
                    if (pending.Length == 65536) { oversized(); pending.Clear(); discard = true; }
                    else pending.Append(ch);
                }
            }
        }
        if (!discard && pending.Length > 0) line(pending.ToString().TrimEnd('\r'));
    }
}
