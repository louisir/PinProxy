using System.ComponentModel;
using PinProxy.Core;

namespace PinProxy.WinDivert;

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

        if (proxy.ConflictsWithReflectionPort(options.ProxyPort))
        {
            Console.Error.WriteLine("error: The local proxy and the reflection listener cannot use the same IPv4 port.");
            return 2;
        }

        if (!ProcessNameRules.TryParseSelection(options.Processes, out var processNames, out var selectionError))
        {
            Console.Error.WriteLine($"error: {selectionError}");
            return 2;
        }

        BackendLog backendLog;
        try
        {
            backendLog = new BackendLog(options.LogPath);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or ArgumentException or NotSupportedException)
        {
            Console.Error.WriteLine($"error: Failed to open log: {ex.Message}");
            return 12;
        }

        using var log = backendLog;
        try
        {
            var runtimeDir = options.WinDivertDirectory;
            if (string.IsNullOrWhiteSpace(runtimeDir) && !options.DryRun)
            {
                runtimeDir = AppContext.BaseDirectory;
            }

            WinDivertRuntime.Configure(runtimeDir, log);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or ArgumentException)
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
            Console.WriteLine("PinProxy WinDivert backend plan");
            Console.WriteLine($"Filter: {TcpRedirector.CaptureFilter(settings.ReflectionPort)}");
            Console.WriteLine($"Proxy: {proxy}");
            Console.WriteLine($"Local reflection port: {options.ProxyPort}");
            Console.WriteLine($"Processes: {string.Join(';', processNames)}");
            Console.WriteLine($"Log: {options.LogPath ?? "(console only)"}");
            return 0;
        }

        using var cts = new CancellationTokenSource();
        void OnCancel(object? sender, ConsoleCancelEventArgs e)
        {
            e.Cancel = true;
            cts.Cancel();
        }

        Console.CancelKeyPress += OnCancel;

        try
        {
            using var stop = options.StopEvent is null ? null : EventWaitHandle.OpenExisting(options.StopEvent);
            using var ready = options.ReadyEvent is null ? null : EventWaitHandle.OpenExisting(options.ReadyEvent);
            log.Info("starting PinProxy WinDivert backend");
            log.Info($"proxy={proxy}");
            log.Info($"reflectionPort={options.ProxyPort}");
            log.Info($"processes={string.Join(';', processNames)}");

            var monitor = stop is null ? Task.CompletedTask : Task.Run(() =>
            {
                if (WaitHandle.WaitAny([stop, cts.Token.WaitHandle]) == 0)
                {
                    cts.Cancel();
                }
            });
            try
            {
                await new TcpRedirector(settings).RunAsync(cts.Token, ready).ConfigureAwait(false);
            }
            finally
            {
                cts.Cancel();
                await monitor.ConfigureAwait(false);
            }

            return 0;
        }
        catch (Exception ex) when (ex is DllNotFoundException or BadImageFormatException or EntryPointNotFoundException)
        {
            log.Error("Unable to load the WinDivert runtime. Check WinDivert.dll and WinDivert64.sys next to PinProxy.WinDivert.exe.");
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
        catch (Exception ex) when (ex is WaitHandleCannotBeOpenedException or UnauthorizedAccessException or ArgumentException)
        {
            log.Error($"Backend startup failed: {ex.Message}");
            return 12;
        }
        finally
        {
            Console.CancelKeyPress -= OnCancel;
        }
    }

    private static void PrintHelp()
    {
        Console.WriteLine("""
        PinProxy.WinDivert

        Self-owned WinDivert TCP IPv4 backend. No DLL injection, no TUN, no third-party process proxy backend.

        Usage:
          PinProxy.WinDivert --proxy <endpoint> --processes <exe1;exe2> [options]

        Options:
          --proxy <endpoint>       Upstream SOCKS5/HTTP proxy, e.g. socks5://127.0.0.1:10808
          --processes <list>       Semicolon-separated process names to proxy.
          --proxy-port <port>      Local TCP reflection port. Default: 34010
          --log <path>             Log file path.
          --windivert-dir <dir>    Directory containing WinDivert.dll and WinDivert64.sys.
          --stop-event <name>      Named event signaled by the tray for graceful shutdown.
          --ready-event <name>     Signaled once the listener and WinDivert are ready.
          --dry-run                Print configuration without opening WinDivert.
          -h, --help               Show help.

        Scope:
          Only IPv4 TCP connections from selected executable names are redirected.
          UDP, IPv6, DNS interception and QUIC are outside this scope.
        """);
    }
}
