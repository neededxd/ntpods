using System.Text;

namespace NTPods.WinUI.Services;

/// Bounded incremental file reader. Opens with sharing on each poll, so a
/// daemon restart/log rotation never keeps an old file handle alive.
public sealed class DiagnosticLogTail(string path)
{
    public const int ReadLimit = 64 * 1024;
    public const int LineLimit = 4096;
    private long _offset = -1;
    private DateTime _created;
    private byte[] _anchor = [];
    private readonly Decoder _decoder = Encoding.UTF8.GetDecoder();
    private string _partial = "";
    private bool _discardPartial;

    public async Task SkipExistingAsync(CancellationToken token)
    {
        _offset = -1;
        ResetText();
        try
        {
            await using var file = Open();
            _created = File.GetCreationTimeUtc(path);
            _offset = file.Length;
            await ReadAnchorAsync(file, token).ConfigureAwait(false);
        }
        catch (FileNotFoundException) { _offset = 0; }
        catch (DirectoryNotFoundException) { _offset = 0; }
    }

    private FileStream Open() => new(path, FileMode.Open, FileAccess.Read,
        FileShare.ReadWrite | FileShare.Delete, 4096, FileOptions.Asynchronous);

    public async Task<IReadOnlyList<string>> ReadAsync(CancellationToken token)
    {
        FileStream file;
        try { file = Open(); }
        catch (FileNotFoundException) { return []; }
        catch (DirectoryNotFoundException) { return []; }
        await using (file)
        {
            var created = File.GetCreationTimeUtc(path);
            bool reset = _offset < 0 || created != _created || file.Length < _offset;
            // Detect truncate-and-regrow or replacement even when creation time
            // and size happen to survive rotation. Pure appends retain the anchor.
            if (!reset && _anchor.Length > 0)
            {
                file.Position = _offset - _anchor.Length;
                var check = new byte[_anchor.Length];
                int count = await file.ReadAsync(check, token).ConfigureAwait(false);
                reset = count != check.Length || !check.AsSpan().SequenceEqual(_anchor);
            }
            if (reset || file.Length - _offset > ReadLimit)
            {
                _offset = Math.Max(0, file.Length - ReadLimit);
                ResetText();
                _discardPartial = _offset != 0;
            }
            _created = created;
            file.Position = _offset;
            var bytes = new byte[ReadLimit];
            int read = await file.ReadAsync(bytes, token).ConfigureAwait(false);
            _offset += read;
            await ReadAnchorAsync(file, token).ConfigureAwait(false);
            if (read == 0) return [];
            var chars = new char[Encoding.UTF8.GetMaxCharCount(read)];
            int used = _decoder.GetChars(bytes, 0, read, chars, 0, false);
            string text = _partial + new string(chars, 0, used);
            var lines = new List<string>();
            int start = 0;
            for (int i = 0; i < text.Length; ++i)
            {
                if (text[i] != '\n') continue;
                if (_discardPartial) _discardPartial = false;
                else
                {
                    string line = text[start..i].TrimEnd('\r');
                    if (line.Length > LineLimit) line = line[..LineLimit] + "…";
                    lines.Add(line);
                }
                start = i + 1;
            }
            _partial = text[start..];
            if (_partial.Length > LineLimit)
            {
                // A malformed/huge unfinished line must not grow without bound.
                _partial = "";
                _discardPartial = true;
            }
            return lines;
        }
    }

    private async Task ReadAnchorAsync(FileStream file, CancellationToken token)
    {
        int size = (int)Math.Min(32, _offset);
        _anchor = new byte[size];
        file.Position = _offset - size;
        int used = 0;
        while (used < size)
        {
            int read = await file.ReadAsync(_anchor.AsMemory(used), token).ConfigureAwait(false);
            if (read == 0) { _anchor = []; break; }
            used += read;
        }
    }

    private void ResetText() { _decoder.Reset(); _partial = ""; _discardPartial = false; _anchor = []; }
}

public sealed class DiagnosticLogBuffer
{
    public const int MaxLines = 2000;
    public const int MaxCharacters = 256 * 1024;
    private readonly Queue<string> _lines = new();
    private int _characters;
    public int Count => _lines.Count;
    public void Clear() { _lines.Clear(); _characters = 0; }
    public void Add(string source, IEnumerable<string> lines)
    {
        foreach (var line in lines)
        {
            string entry = $"[{source}] {line}";
            if (entry.Length > DiagnosticLogTail.LineLimit + 64) entry = entry[..(DiagnosticLogTail.LineLimit + 64)];
            _lines.Enqueue(entry);
            _characters += entry.Length + Environment.NewLine.Length;
            while (_lines.Count > MaxLines || _characters > MaxCharacters)
                _characters -= _lines.Dequeue().Length + Environment.NewLine.Length;
        }
    }
    public override string ToString() => string.Join(Environment.NewLine, _lines);
}
