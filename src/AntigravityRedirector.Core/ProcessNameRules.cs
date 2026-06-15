namespace AntigravityRedirector.Core;

public static class ProcessNameRules
{
    public const string AntigravityProcesses =
        "Antigravity.exe;Antigravity IDE.exe;language_server.exe;language_server_windows.exe;language_server_windows_x64.exe;node.exe;agy.exe";

    public const string DirectProxyProcesses =
        "v2rayN.exe;wv2ray.exe;v2ray.exe;xray.exe;sing-box.exe;antigravity-redirector-tray.exe;antigravity-redirector-windivert.exe";

    public static string NormalizeProcessName(string processName)
    {
        var trimmed = processName.Trim();
        if (trimmed.Length == 0)
        {
            return string.Empty;
        }

        return trimmed.EndsWith(".exe", StringComparison.OrdinalIgnoreCase)
            ? trimmed
            : trimmed + ".exe";
    }

    public static IReadOnlyList<string> SplitProcessNames(string processNames)
    {
        return processNames
            .Split(';', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries)
            .Select(NormalizeProcessName)
            .Where(processName => processName.Length > 0)
            .Distinct(StringComparer.OrdinalIgnoreCase)
            .Order(StringComparer.OrdinalIgnoreCase)
            .ToArray();
    }
}
