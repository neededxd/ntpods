using System.IO.Compression;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using NTPods.WinUI.Services;

internal static class FirmwareTests
{
    public static void VerifyBundle(string archivePath, string manifestPath)
    {
        string root = Path.Combine(Path.GetTempPath(), "ntpods-firmware-tests-" + Guid.NewGuid().ToString("N"));
        try
        {
            using var manifestStream = File.OpenRead(manifestPath);
            var manifest = FirmwareBundle.ReadManifest(manifestStream);
            using var archive = File.OpenRead(archivePath);
            var bundle = FirmwareBundle.Prepare(archive, manifest, root);
            FirmwareBundle.ValidateCache(bundle.Directory, manifest);
            Console.WriteLine($"Actual offline bundle verified: {manifest.Files.Count} files, bridge {manifest.Version}. No helper executed and no hardware changed.");
        }
        finally { if (Directory.Exists(root)) Cleanup(root); }
    }
    private static void Cleanup(string root)
    {
        if (!Path.GetFullPath(root).StartsWith(Path.GetFullPath(Path.GetTempPath()), StringComparison.OrdinalIgnoreCase)
            || !Path.GetFileName(root).StartsWith("ntpods-firmware-tests-", StringComparison.Ordinal)) throw new Exception("Unsafe test cleanup path.");
        foreach (var file in Directory.EnumerateFiles(root, "*", SearchOption.AllDirectories)) File.Delete(file);
        foreach (var directory in Directory.EnumerateDirectories(root, "*", SearchOption.AllDirectories).OrderByDescending(p => p.Length)) Directory.Delete(directory);
        Directory.Delete(root);
    }
    private static void Require(bool value, string message) { if (!value) throw new Exception(message); }
    private static void Reject(Action action, string message)
    {
        try { action(); }
        catch (InvalidDataException) { return; }
        throw new Exception(message);
    }
    private static string Hash(byte[] bytes) => Convert.ToHexString(SHA256.HashData(bytes)).ToLowerInvariant();
    private static (byte[] Zip, FirmwareBundleManifest Manifest) Bundle(params (string Name, byte[] Bytes)[] entries)
    {
        using var stream = new MemoryStream();
        using (var archive = new ZipArchive(stream, ZipArchiveMode.Create, true))
            foreach (var entry in entries)
            {
                using var file = archive.CreateEntry(entry.Name).Open(); file.Write(entry.Bytes);
            }
        byte[] zip = stream.ToArray();
        var bridge = entries.First(e => e.Name == "bridge.uf2");
        return (zip, new FirmwareBundleManifest
        {
            SchemaVersion = 1, Board = FirmwareBundle.Board, Version = "0.2.0", ArchiveSha256 = Hash(zip),
            Firmware = new() { File = bridge.Name, Bytes = bridge.Bytes.Length, Sha256 = Hash(bridge.Bytes) },
            Files = entries.Select(e => new FirmwareBundleFile { Path = e.Name, Bytes = e.Bytes.Length, Sha256 = Hash(e.Bytes) }).ToList(),
        });
    }
    public static async Task RunAsync()
    {
        var payload = new[] { (FirmwareBundle.HelperName, Encoding.UTF8.GetBytes("fake helper; never execute")),
            ("bridge.uf2", Encoding.UTF8.GetBytes("fixture firmware")), ("licenses/vendor.txt", Encoding.UTF8.GetBytes("fixture license")) };
        var fixture = Bundle(payload);
        string root = Path.GetFullPath(Path.Combine(Path.GetTempPath(), "ntpods-firmware-tests-" + Guid.NewGuid().ToString("N")));
        Directory.CreateDirectory(root);
        try
        {
            using var archive = new MemoryStream(fixture.Zip);
            var prepared = FirmwareBundle.Prepare(archive, fixture.Manifest, root);
            Require(File.ReadAllText(Path.Combine(prepared.Directory, "bridge.uf2")) == "fixture firmware", "Embedded bytes changed during extraction.");
            using var same = new MemoryStream(fixture.Zip);
            Require(FirmwareBundle.Prepare(same, fixture.Manifest, root).Directory == prepared.Directory, "Valid cache was not reused.");
            File.WriteAllText(Path.Combine(prepared.Directory, "unexpected.dll"), "not allowed");
            Reject(() => FirmwareBundle.ValidateCache(prepared.Directory, fixture.Manifest), "Unmanifested cached code was accepted.");
            File.Delete(Path.Combine(prepared.Directory, "unexpected.dll"));
            File.WriteAllText(Path.Combine(prepared.Directory, FirmwareBundle.HelperName), "tampered");
            Reject(() => FirmwareBundle.ValidateCache(prepared.Directory, fixture.Manifest), "Corrupt helper was accepted.");
            using var restore = new MemoryStream(fixture.Zip);
            FirmwareBundle.Prepare(restore, fixture.Manifest, root);
            FirmwareBundle.ValidateCache(prepared.Directory, fixture.Manifest);
            foreach (string path in new[] { "../escape", "/absolute", "C:/escape", "folder\\escape", "a/../b", "a//b", "file:stream", "NUL.txt", "a/COM1.exe", "trail. ", "a/./b" })
                Reject(() => FirmwareBundle.ValidatePath(path), "Unsafe archive path accepted: " + path);
            var corrupt = fixture.Zip.ToArray(); corrupt[10] ^= 1;
            Reject(() => FirmwareBundle.Prepare(new MemoryStream(corrupt), fixture.Manifest, root), "Wrong archive hash accepted.");
            var traversal = Bundle(payload.Append(("../escape", Encoding.UTF8.GetBytes("bad"))).ToArray());
            Reject(() => FirmwareBundle.Prepare(new MemoryStream(traversal.Zip), traversal.Manifest, root), "Traversal archive was accepted.");
            var windowsPaths = Bundle(payload.Select(e => (e.Item1.Replace('/', '\\'), e.Item2)).ToArray());
            foreach (var file in windowsPaths.Manifest.Files) file.Path = file.Path.Replace('\\', '/');
            var windowsPrepared = FirmwareBundle.Prepare(new MemoryStream(windowsPaths.Zip), windowsPaths.Manifest, root);
            FirmwareBundle.ValidateCache(windowsPrepared.Directory, windowsPaths.Manifest);
            var duplicate = Bundle(payload.Append(("BRIDGE.UF2", Encoding.UTF8.GetBytes("duplicate"))).ToArray());
            Reject(() => FirmwareBundle.Prepare(new MemoryStream(duplicate.Zip), duplicate.Manifest, root), "Case-colliding entries were accepted.");
            var extra = Bundle(payload.Append(("extra.dll", Encoding.UTF8.GetBytes("extra"))).ToArray());
            extra.Manifest.Files.RemoveAt(extra.Manifest.Files.Count - 1);
            Reject(() => FirmwareBundle.Prepare(new MemoryStream(extra.Zip), extra.Manifest, root), "Unmanifested archive entry was accepted.");
            var missing = Bundle(payload); missing.Manifest.Files.Add(new() { Path = "missing.dll", Bytes = 0, Sha256 = Hash([]) });
            Reject(() => FirmwareBundle.Prepare(new MemoryStream(missing.Zip), missing.Manifest, root), "Missing archive entry was accepted.");

            string inspection = JsonSerializer.Serialize(new { @event = "inspection", firmware = new
            { version = fixture.Manifest.Version, board = fixture.Manifest.Board, sha256 = fixture.Manifest.Firmware.Sha256, bytes = fixture.Manifest.Firmware.Bytes },
                targets = new[] { new { serial = "TEST123", mode = "factory", label = "Fixture dongle", can_flash = true, reason = "", location_paths = new[] { "USBROOT(TEST)" }, identity_token = "keep-me" } }, message = "Ready" });
            var protocol = new DongleSetupProtocol(fixture.Manifest);
            protocol.Accept(inspection);
            Require(protocol.Error is null && protocol.Inspection?.Targets.Count == 1
                && protocol.Inspection.Targets[0].Payload.GetProperty("identity_token").GetString() == "keep-me", "Inspection lost physical identity metadata.");
            var recovery = new DongleSetupProtocol(fixture.Manifest);
            recovery.Accept(inspection.Replace("\"factory\"", "\"bootloader\"").Replace("\"can_flash\":true", "\"can_flash\":false"));
            Require(recovery.Inspection?.Targets[0].Mode == "bootloader" && !recovery.Inspection.Targets[0].CanFlash,
                "Unknown bootloader was hidden or enabled for flashing.");
            var progress = protocol.Accept("{\"event\":\"progress\",\"phase\":\"write\",\"message\":\"Writing\",\"completed_bytes\":2,\"total_bytes\":4}");
            Require(progress?.CompletedBytes == 2 && progress.TotalBytes == 4, "Byte progress was not decoded.");
            protocol.Accept("{\"event\":\"result\",\"success\":true,\"message\":\"Verified\",\"backup_path\":\"C:/fixture\"}");
            Require(protocol.Finish(0, "").Success && !protocol.Finish(3, "failure").Success, "Exit failure was presented as success.");
            protocol.Accept("{\"event\":\"result\",\"success\":true}");
            Require(!protocol.Finish(0, "").Success, "Duplicate final results accepted.");
            var mismatch = new DongleSetupProtocol(fixture.Manifest);
            mismatch.Accept(inspection.Replace("0.2.0", "9.9.9"));
            Require(mismatch.Error is not null, "Helper firmware mismatch was accepted.");
            foreach (string bad in new[] { "not json", "{\"event\":\"other\"}", "{\"event\":\"progress\",\"completed_bytes\":5,\"total_bytes\":4}", "{\"event\":\"result\",\"success\":\"yes\"}" })
            {
                var invalid = new DongleSetupProtocol(fixture.Manifest); invalid.Accept(bad);
                Require(!invalid.Finish(0, "").Success, "Malformed helper output reported success.");
            }
            Require(!new DongleSetupProtocol(fixture.Manifest).Finish(0, "").Success, "Missing final result reported success.");
            var lines = new List<string>(); int oversized = 0;
            await DongleSetupHelper.DrainLinesAsync(new StringReader(new string('x', 70000) + "\nvalid\r\nlast"), lines.Add, () => oversized++);
            Require(oversized == 1 && lines.SequenceEqual(new[] { "valid", "last" }), "Oversized output blocked later diagnostics.");
        }
        finally
        {
            // Only this unique test directory; never delete a computed ancestor.
            Cleanup(root);
        }
    }
}
