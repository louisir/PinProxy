using System.ComponentModel;
using AntigravityRedirector.Core;

namespace AntigravityRedirector.WinDivert;

internal static class Program
{
    public static async Task<int> Main(string[] args)
    {
        Console.OutputEncoding = System.Text.Encoding.UTF8;

        var options = BackendOptions.Parse(args);
        if (options.Help)
        {
            PrintHelp();
            return 0;
        }

        if (options.Errors.Count > 0)
        {
            foreach (var error in options.Errors)
            {
                Console.Error.WriteLine($"error: {error}");
            }

            PrintHelp();
            return 2;
        }

        if (!ProxyEndpoint.TryParse(options.Proxy, "socks5", out var proxy, out var proxyError) || proxy is null)
        {
            Console.Error.WriteLine($"error: {proxyError ?? "Invalid proxy endpoint."}");
            return 2;
        }

        var processNames = ProcessNameRules.SplitProcessNames(options.Processes);
        if (processNames.Count == 0)
        {
            Console.Error.WriteLine("error: At least one process name must be selected.");
            return 2;
        }

        using var log = new BackendLog(options.LogPath);
        try
        {
            WinDivertRuntime.Configure(options.WinDivertDirectory, log);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or System.ComponentModel.Win32Exception)
        {
            log.Error(ex.Message);
            return 12;
        }

        var settings = new RedirectorSettings(
            proxy,
            processNames,
            options.ProxyPort,
            log);

        if (options.DryRun)
        {
            Console.WriteLine("WinDivert backend plan");
            Console.WriteLine($"Proxy: {proxy}");
            Console.WriteLine($"Local reflection port: {options.ProxyPort}");
            Console.WriteLine($"Processes: {string.Join(';', processNames)}");
            Console.WriteLine($"Log: {options.LogPath ?? "(console only)"}");
            return 0;
        }

        using var cts = new CancellationTokenSource();
        Console.CancelKeyPress += (_, e) =>
        {
            e.Cancel = true;
            cts.Cancel();
        };

        try
        {
            log.Info("starting self-owned WinDivert backend");
            log.Info($"proxy={proxy}");
            log.Info($"reflectionPort={options.ProxyPort}");
            log.Info($"processes={string.Join(';', processNames)}");

            using var redirector = new TcpRedirector(settings);
            await redirector.RunAsync(cts.Token).ConfigureAwait(false);
            return 0;
        }
        catch (DllNotFoundException ex)
        {
            log.Error("WinDivert.dll was not found. Put WinDivert.dll and WinDivert64.sys next to antigravity-redirector-windivert.exe or on PATH.");
            log.Error(ex.Message);
            return 10;
        }
        catch (Win32Exception ex)
        {
            log.Error($"WinDivert backend failed: {ex.Message} ({ex.NativeErrorCode})");
            return ex.NativeErrorCode == 5 ? 5 : 11;
        }
        catch (OperationCanceledException)
        {
            log.Info("stopped");
            return 0;
        }
    }

    private static void PrintHelp()
    {
        Console.WriteLine("""
        antigravity-redirector-windivert

        Self-owned WinDivert TCP IPv4 backend. No DLL injection, no TUN, no third-party process proxy backend.

        Usage:
          antigravity-redirector-windivert --proxy <endpoint> --processes <exe1;exe2> [options]

        Options:
          --proxy <endpoint>       Upstream SOCKS5/HTTP proxy, e.g. socks5://127.0.0.1:10808
          --processes <list>       Semicolon-separated process names to proxy.
          --proxy-port <port>      Local TCP reflection port. Default: 34010
          --log <path>             Log file path.
          --windivert-dir <dir>    Directory containing WinDivert.dll and WinDivert64.sys.
          --dry-run                Print configuration without opening WinDivert.
          -h, --help               Show help.

        Scope:
          TCP IPv4 only. UDP, IPv6, DNS interception, and QUIC are intentionally not enabled in this MVP.
        """);
    }
}
