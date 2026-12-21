namespace PinProxy.Core;

public static class ProcessNameRules
{
    public const string DirectProxyProcesses =
        "v2rayN.exe;wv2ray.exe;v2ray.exe;xray.exe;sing-box.exe;PinProxy.exe;PinProxy.WinDivert.exe";

    private static readonly HashSet<string> Direct =
        SplitProcessNames(DirectProxyProcesses).ToHashSet(StringComparer.OrdinalIgnoreCase);

    public static string NormalizeProcessName(string? processName)
    {
        var input = processName?.Trim() ?? "";
        if (input.Length >= 2 && input[0] == '"' && input[^1] == '"')
        {
            input = input[1..^1];
        }

        if (input.IndexOfAny([';', '"', '*', '?', '|', '<', '>']) >= 0 || input.Any(char.IsControl))
        {
            return "";
        }

        // PinProxy selects by file name, including when a quoted path was pasted.
        var name = input[(input.LastIndexOfAny(['\\', '/']) + 1)..];
        if (name.Length == 0 || name != name.Trim() || name.Contains(':') || name.EndsWith('.') ||
            name.Equals(".exe", StringComparison.OrdinalIgnoreCase))
        {
            return "";
        }

        if (!name.EndsWith(".exe", StringComparison.OrdinalIgnoreCase))
        {
            name += ".exe";
        }

        return name.Length <= 255 ? name : "";
    }

    public static bool IsSelectable(string normalizedName) =>
        normalizedName.Length > 0 && !Direct.Contains(normalizedName);

    public static IReadOnlyList<string> SplitProcessNames(string processNames) =>
        processNames.Split(';', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries)
            .Select(NormalizeProcessName)
            .Where(name => name.Length > 0)
            .Distinct(StringComparer.OrdinalIgnoreCase)
            .Order(StringComparer.OrdinalIgnoreCase)
            .ToArray();

    public static bool TryParseSelection(string text, out string[] names, out string? error)
    {
        names = [];
        var selection = new SortedSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (var item in text.Split(';', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries))
        {
            var name = NormalizeProcessName(item);
            if (!IsSelectable(name))
            {
                error = name.Length == 0
                    ? $"无效的进程名「{item}」。请输入 exe 文件名或路径。"
                    : $"{name} 必须直连，无法加入代理列表。";
                return false;
            }

            selection.Add(name);
        }

        if (selection.Count == 0)
        {
            error = "请至少指定一个进程名。";
            return false;
        }

        names = selection.ToArray();
        error = null;
        return true;
    }
}
