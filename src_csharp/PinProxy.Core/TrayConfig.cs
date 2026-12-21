using System.Text.Json;

namespace PinProxy.Core;

public sealed record TrayConfig
{
    public string Proxy { get; set; } = "socks5://127.0.0.1:10808";

    public bool AutoStartWinDivertBackend { get; set; }

    public ushort WinDivertReflectionPort { get; set; } = 34010;

    public List<string> SelectedProcessNames { get; set; } = [];

    public static TrayConfig CreateDefault() => new();

    public bool ShouldAutoStart() => AutoStartWinDivertBackend && SelectedProcessNames.Count > 0;

    public void Normalize()
    {
        SelectedProcessNames = new ProcessSelection(SelectedProcessNames ?? []).Selected.ToList();
        if (WinDivertReflectionPort == 0)
        {
            WinDivertReflectionPort = 34010;
        }
    }
}

public static class TrayConfigStore
{
    public const string FileName = "tray-config.json";

    public static string UserDirectory
    {
        get
        {
            var appData = Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData);
            return Path.Combine(appData, "PinProxy");
        }
    }

    public static string UserConfigPath => Path.Combine(UserDirectory, FileName);

    public static string WinDivertLogPath => Path.Combine(UserDirectory, "windivert-backend.log");

    public static TrayConfig Load(string? path = null)
    {
        path ??= UserConfigPath;
        if (!File.Exists(path))
        {
            var defaultConfig = TrayConfig.CreateDefault();
            Save(defaultConfig, path);
            return defaultConfig;
        }

        var json = File.ReadAllText(path);
        var config = JsonSerializer.Deserialize<TrayConfig>(json, CoreJson.Options)
            ?? TrayConfig.CreateDefault();
        config.Normalize();
        return config;
    }

    public static void Save(TrayConfig config, string? path = null)
    {
        path = Path.GetFullPath(path ?? UserConfigPath);
        var directory = Path.GetDirectoryName(path)!;
        Directory.CreateDirectory(directory);
        config.Normalize();
        var json = JsonSerializer.Serialize(config, CoreJson.Options);
        var tempPath = Path.Combine(directory, Path.GetRandomFileName());
        try
        {
            File.WriteAllText(tempPath, json + Environment.NewLine);
            File.Move(tempPath, path, overwrite: true);
        }
        finally
        {
            File.Delete(tempPath);
        }
    }
}
