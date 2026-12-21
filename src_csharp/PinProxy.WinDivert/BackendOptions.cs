using System.Globalization;

namespace PinProxy.WinDivert;

internal sealed class BackendOptions
{
    public string Proxy { get; private set; } = "socks5://127.0.0.1:10808";

    public string Processes { get; private set; } = string.Empty;

    public ushort ProxyPort { get; private set; } = 34010;

    public string? LogPath { get; private set; }

    public string? WinDivertDirectory { get; private set; }

    public string? StopEvent { get; private set; }

    public string? ReadyEvent { get; private set; }

    public bool DryRun { get; private set; }

    public bool Help { get; private set; }

    public List<string> Errors { get; } = [];

    public static BackendOptions Parse(string[] args)
    {
        var options = new BackendOptions();
        var index = 0;

        while (index < args.Length)
        {
            var arg = args[index++];
            var (name, inlineValue) = SplitOption(arg);
            switch (name)
            {
                case "-h":
                case "--help":
                    options.Help = true;
                    break;
                case "--proxy":
                    options.Proxy = ReadValue(name, inlineValue, args, ref index, options.Errors) ?? options.Proxy;
                    break;
                case "--processes":
                    options.Processes = ReadValue(name, inlineValue, args, ref index, options.Errors) ?? string.Empty;
                    break;
                case "--proxy-port":
                    var portText = ReadValue(name, inlineValue, args, ref index, options.Errors);
                    if (portText is null || portText.Length > 5 ||
                        !ushort.TryParse(portText, NumberStyles.None, CultureInfo.InvariantCulture, out var port) || port == 0)
                    {
                        options.Errors.Add($"Invalid --proxy-port value: {portText}");
                    }
                    else
                    {
                        options.ProxyPort = port;
                    }

                    break;
                case "--log":
                    options.LogPath = ReadValue(name, inlineValue, args, ref index, options.Errors);
                    break;
                case "--windivert-dir":
                    options.WinDivertDirectory = ReadValue(name, inlineValue, args, ref index, options.Errors);
                    break;
                case "--stop-event":
                    options.StopEvent = ReadValue(name, inlineValue, args, ref index, options.Errors);
                    break;
                case "--ready-event":
                    options.ReadyEvent = ReadValue(name, inlineValue, args, ref index, options.Errors);
                    break;
                case "--dry-run":
                    options.DryRun = true;
                    break;
                default:
                    options.Errors.Add($"Unknown option: {arg}");
                    break;
            }
        }

        return options;
    }

    private static (string Name, string? InlineValue) SplitOption(string arg)
    {
        var equalIndex = arg.IndexOf('=', StringComparison.Ordinal);
        return equalIndex < 0
            ? (arg, null)
            : (arg[..equalIndex], arg[(equalIndex + 1)..]);
    }

    private static string? ReadValue(
        string optionName,
        string? inlineValue,
        string[] args,
        ref int index,
        ICollection<string> errors)
    {
        if (inlineValue is not null)
        {
            if (string.IsNullOrWhiteSpace(inlineValue)) errors.Add($"Missing value for {optionName}");
            return inlineValue;
        }

        if (index >= args.Length || string.IsNullOrWhiteSpace(args[index]) ||
            args[index].StartsWith("--", StringComparison.Ordinal) || args[index] == "-h")
        {
            errors.Add($"Missing value for {optionName}");
            return null;
        }

        return args[index++];
    }
}
