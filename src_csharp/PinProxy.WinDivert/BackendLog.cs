using PinProxy.Core;

namespace PinProxy.WinDivert;

internal sealed class BackendLog : IDisposable
{
    private readonly object _lock = new();
    private readonly string? _path;
    private readonly long _rotateAt;
    private StreamWriter? _writer;

    public BackendLog(string? path) : this(path,
        string.Equals(path, TrayConfigStore.WinDivertLogPath, StringComparison.OrdinalIgnoreCase)
            ? 5 * 1024 * 1024 : long.MaxValue)
    {
    }

    internal BackendLog(string? path, long rotateAt)
    {
        if (string.IsNullOrWhiteSpace(path))
        {
            return;
        }

        var directory = Path.GetDirectoryName(path);
        if (!string.IsNullOrWhiteSpace(directory))
        {
            Directory.CreateDirectory(directory);
        }

        _path = path;
        _rotateAt = rotateAt;
        _writer = Open(path);
    }

    private static StreamWriter Open(string path) =>
        new(new FileStream(path, FileMode.Append, FileAccess.Write, FileShare.ReadWrite)) { AutoFlush = true };

    public void Info(string message) => Write("INFO", message);

    public void Warn(string message) => Write("WARN", message);

    public void Error(string message) => Write("ERROR", message);

    private void Write(string level, string message)
    {
        var line = $"{DateTimeOffset.Now:yyyy-MM-dd HH:mm:ss.fff zzz} [{level}] {message}";
        lock (_lock)
        {
            try { Console.WriteLine(line); }
            catch (IOException) { /* A parent process may have closed its pipe. */ }

            if (_writer is null || _path is null) return;
            try
            {
                if (_writer.BaseStream.Position >= _rotateAt)
                {
                    _writer.Dispose();
                    File.Move(_path, _path + ".1", overwrite: true);
                    _writer = Open(_path);
                }

                _writer.WriteLine(line);
            }
            catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
            {
                // A full disk or a locked archive must not stop packet reinjection.
                CloseWriter();
                try { Console.Error.WriteLine($"Log file disabled: {ex.Message}"); }
                catch (IOException) { }
            }
        }
    }

    private void CloseWriter()
    {
        try { _writer?.Dispose(); }
        catch (IOException) { }
        _writer = null;
    }

    public void Dispose()
    {
        lock (_lock)
        {
            CloseWriter();
        }
    }
}
