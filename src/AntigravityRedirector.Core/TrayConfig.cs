using System.Text.Json;

namespace AntigravityRedirector.Core;

public sealed class TrayConfig
{
    public string Proxy { get; set; } = "socks5://127.0.0.1:10808";

    public bool AutoStartWinDivertBackend { get; set; }

    public ushort WinDivertReflectionPort { get; set; } = 34010;

    public string? WinDivertBackendPath { get; set; }

    public string? WinDivertRuntimeDirectory { get; set; }

    public List<string> SelectedProcessNames { get; set; } = [];

    public static TrayConfig CreateDefault()
    {
        return new TrayConfig
        {
            SelectedProcessNames = ProcessNameRules.SplitProcessNames(ProcessNameRules.AntigravityProcesses).ToList()
        };
    }

    public void Normalize()
    {
        SelectedProcessNames = SelectedProcessNames
            .Select(ProcessNameRules.NormalizeProcessName)
            .Where(processName => processName.Length > 0)
            .Distinct(StringComparer.OrdinalIgnoreCase)
            .Order(StringComparer.OrdinalIgnoreCase)
            .ToList();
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
            return Path.Combine(appData, "AntigravityRedirector");
        }
    }

    public static string UserConfigPath => Path.Combine(UserDirectory, FileName);

    public static string WinDivertLogPath => Path.Combine(UserDirectory, "windivert-backend.log");

    public static TrayConfig Load()
    {
        if (!File.Exists(UserConfigPath))
        {
            var defaultConfig = TrayConfig.CreateDefault();
            Save(defaultConfig);
            return defaultConfig;
        }

        var json = File.ReadAllText(UserConfigPath);
        var config = JsonSerializer.Deserialize<TrayConfig>(json, CoreJson.Options)
            ?? TrayConfig.CreateDefault();
        config.Normalize();
        return config;
    }

    public static void Save(TrayConfig config)
    {
        Directory.CreateDirectory(UserDirectory);
        config.Normalize();
        var json = JsonSerializer.Serialize(config, CoreJson.Options);
        File.WriteAllText(UserConfigPath, json + Environment.NewLine);
    }
}
