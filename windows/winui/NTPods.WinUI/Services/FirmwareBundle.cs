using System.IO.Compression;
using System.Reflection;
using System.Security.Cryptography;
using System.Text.Json;

namespace NTPods.WinUI.Services;

public sealed class FirmwareArtifact
{
    public string File { get; set; } = "";
    public string Sha256 { get; set; } = "";
    public long Bytes { get; set; }
}
public sealed class FirmwareBundleFile
{
    public string Path { get; set; } = "";
    public string Sha256 { get; set; } = "";
    public long Bytes { get; set; }
}
public sealed class FirmwareBundleManifest
{
    public int SchemaVersion { get; set; }
    public string Board { get; set; } = "";
    public string Version { get; set; } = "";
    public FirmwareArtifact Firmware { get; set; } = new();
    public List<FirmwareBundleFile> Files { get; set; } = [];
    public string ArchiveSha256 { get; set; } = "";
}
public sealed record PreparedFirmwareBundle(string Directory, FirmwareBundleManifest Manifest);

/// Verified offline resources, extracted independently of the UI thread. No
/// archive path or cached file is trusted merely because its directory exists.
public static class FirmwareBundle
{
    public const string Board = "ezurio-450-00185-rp2040-cyw20820";
    public const string HelperName = "NTPods-DongleSetup.exe";
    private static readonly JsonSerializerOptions JsonOptions = new() { PropertyNameCaseInsensitive = true };
    public static FirmwareBundleManifest ReadEmbeddedManifest()
    {
        using var stream = Assembly.GetExecutingAssembly().GetManifestResourceStream("firmware.if820.manifest.json")
            ?? throw new InvalidDataException("The bundled firmware manifest is missing.");
        return ReadManifest(stream);
    }
    public static FirmwareBundleManifest ReadManifest(Stream stream)
    {
        var manifest = JsonSerializer.Deserialize<FirmwareBundleManifest>(stream, JsonOptions)
            ?? throw new InvalidDataException("Invalid firmware manifest.");
        ValidateManifest(manifest);
        return manifest;
    }
    public static Task<PreparedFirmwareBundle> PrepareEmbeddedAsync() => Task.Run(() =>
    {
        var manifest = ReadEmbeddedManifest();
        using var archive = Assembly.GetExecutingAssembly().GetManifestResourceStream("firmware.if820.bundle.zip")
            ?? throw new InvalidDataException("The offline dongle setup bundle is missing.");
        var root = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "NTPods", "firmware");
        return Prepare(archive, manifest, root);
    });

    public static PreparedFirmwareBundle Prepare(Stream archiveStream, FirmwareBundleManifest manifest, string cacheRoot)
    {
        ValidateManifest(manifest);
        if (!archiveStream.CanSeek || archiveStream.Length > 512L * 1024 * 1024)
            throw new InvalidDataException("Invalid setup archive size.");
        archiveStream.Position = 0;
        if (!HashMatches(SHA256.HashData(archiveStream), manifest.ArchiveSha256))
            throw new InvalidDataException("The setup archive failed SHA-256 verification.");
        archiveStream.Position = 0;
        using var zip = new ZipArchive(archiveStream, ZipArchiveMode.Read, leaveOpen: true);
        var expected = manifest.Files.ToDictionary(f => f.Path, StringComparer.OrdinalIgnoreCase);
        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (var entry in zip.Entries)
        {
            // Windows Compress-Archive uses backslashes. Normalize separators
            // before validation and duplicate detection; never normalize '..'.
            string name = entry.FullName.Replace('\\', '/');
            if (name.EndsWith('/'))
            {
                ValidatePath(name.TrimEnd('/'));
                if (!expected.Keys.Any(p => p.StartsWith(name, StringComparison.OrdinalIgnoreCase)))
                    throw new InvalidDataException("Unexpected archive directory.");
                continue;
            }
            ValidatePath(name);
            if (((entry.ExternalAttributes >> 16) & 0xF000) == 0xA000 || !seen.Add(name)
                || !expected.TryGetValue(name, out var file) || entry.Length != file.Bytes)
                throw new InvalidDataException("Unexpected, duplicate or invalid archive entry.");
        }
        if (seen.Count != expected.Count) throw new InvalidDataException("The setup archive is incomplete.");
        var root = Path.GetFullPath(cacheRoot);
        Directory.CreateDirectory(root);
        RejectReparse(root);
        var destination = Path.Combine(root, manifest.ArchiveSha256.ToLowerInvariant());
        if (Directory.Exists(destination))
        {
            try { ValidateCache(destination, manifest); return new(destination, manifest); }
            catch (InvalidDataException)
            {
                // Retain a damaged cache for diagnosis; never execute it or merge
                // fresh files into an untrusted directory tree.
                RejectReparse(destination);
                Directory.Move(destination, destination + ".invalid-" + Guid.NewGuid().ToString("N"));
            }
        }
        var staging = Path.Combine(root, ".extract-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(staging);
        foreach (var entry in zip.Entries.Where(e => !e.FullName.Replace('\\', '/').EndsWith('/')))
        {
            var target = ChildPath(staging, entry.FullName.Replace('\\', '/'));
            Directory.CreateDirectory(Path.GetDirectoryName(target)!);
            using var input = entry.Open();
            using var output = new FileStream(target, FileMode.CreateNew, FileAccess.Write, FileShare.None);
            input.CopyTo(output);
        }
        ValidateCache(staging, manifest);
        Directory.Move(staging, destination);
        return new(destination, manifest);
    }

    public static void ValidateCache(string directory, FirmwareBundleManifest manifest)
    {
        ValidateManifest(manifest);
        RejectReparse(directory);
        var actual = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        var pending = new Stack<string>(); pending.Push(directory);
        while (pending.Count > 0)
        {
            foreach (var entry in Directory.EnumerateFileSystemEntries(pending.Pop()))
            {
                RejectReparse(entry);
                if (Directory.Exists(entry)) pending.Push(entry);
                else actual.Add(Path.GetRelativePath(directory, entry).Replace('\\', '/'));
            }
        }
        if (!actual.SetEquals(manifest.Files.Select(f => f.Path)))
            throw new InvalidDataException("The setup cache contains missing or unexpected files.");
        foreach (var file in manifest.Files)
        {
            var path = ChildPath(directory, file.Path);
            using var stream = File.OpenRead(path);
            if (stream.Length != file.Bytes || !HashMatches(SHA256.HashData(stream), file.Sha256))
                throw new InvalidDataException("The setup cache failed verification: " + file.Path);
        }
    }

    private static void ValidateManifest(FirmwareBundleManifest m)
    {
        if (m.SchemaVersion != 1 || m.Board != Board || string.IsNullOrWhiteSpace(m.Version)
            || !ValidHash(m.ArchiveSha256) || m.Files.Count is 0 or > 4096)
            throw new InvalidDataException("Unsupported firmware manifest.");
        var paths = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        long total = 0;
        foreach (var file in m.Files)
        {
            ValidatePath(file.Path);
            if (!paths.Add(file.Path) || !ValidHash(file.Sha256) || file.Bytes < 0 || file.Bytes > 512L * 1024 * 1024)
                throw new InvalidDataException("Invalid firmware file record.");
            total = checked(total + file.Bytes);
        }
        if (total > 1024L * 1024 * 1024 || !paths.Contains(HelperName))
            throw new InvalidDataException("Invalid setup payload.");
        ValidatePath(m.Firmware.File);
        var firmware = m.Files.SingleOrDefault(f => f.Path.Equals(m.Firmware.File, StringComparison.OrdinalIgnoreCase));
        if (firmware is null || !ValidHash(m.Firmware.Sha256) || firmware.Bytes != m.Firmware.Bytes
            || !firmware.Sha256.Equals(m.Firmware.Sha256, StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException("The bundled bridge does not match its manifest.");
    }
    public static void ValidatePath(string path)
    {
        if (string.IsNullOrWhiteSpace(path) || path.Length > 240 || path.Contains('\\') || path.Contains(':') || Path.IsPathRooted(path))
            throw new InvalidDataException("Unsafe setup path.");
        foreach (string part in path.Split('/'))
        {
            string stem = part.Split('.')[0].ToUpperInvariant();
            if (part.Length == 0 || part is "." or ".." || part.EndsWith('.') || part.EndsWith(' ')
                || part.IndexOfAny(Path.GetInvalidFileNameChars()) >= 0
                || stem is "CON" or "PRN" or "AUX" or "NUL"
                || (stem.Length == 4 && (stem.StartsWith("COM") || stem.StartsWith("LPT")) && stem[3] is >= '1' and <= '9'))
                throw new InvalidDataException("Unsafe setup path component.");
        }
    }
    private static string ChildPath(string root, string relative)
    {
        ValidatePath(relative);
        string prefix = Path.GetFullPath(root).TrimEnd(Path.DirectorySeparatorChar) + Path.DirectorySeparatorChar;
        string full = Path.GetFullPath(Path.Combine(root, relative.Replace('/', Path.DirectorySeparatorChar)));
        if (!full.StartsWith(prefix, StringComparison.OrdinalIgnoreCase)) throw new InvalidDataException("Setup path escapes its directory.");
        return full;
    }
    private static void RejectReparse(string path)
    {
        if ((File.GetAttributes(path) & FileAttributes.ReparsePoint) != 0)
            throw new InvalidDataException("Setup folders cannot contain symbolic links or junctions.");
    }
    private static bool ValidHash(string value) => value.Length == 64 && value.All(Uri.IsHexDigit);
    private static bool HashMatches(byte[] bytes, string expected) => Convert.ToHexString(bytes).Equals(expected, StringComparison.OrdinalIgnoreCase);
}
