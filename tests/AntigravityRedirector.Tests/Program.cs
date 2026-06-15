using AntigravityRedirector.Core;
using System.Text.Json;

var tests = new (string Name, Action Body)[]
{
    ("parses socks endpoint without scheme", ParsesSocksEndpointWithoutScheme),
    ("parses http endpoint", ParsesHttpEndpoint),
    ("rejects unsupported proxy scheme", RejectsUnsupportedProxyScheme),
    ("rejects advertised but unimplemented proxy schemes", RejectsUnimplementedProxySchemes),
    ("normalizes process names", NormalizesProcessNames),
    ("splits process name list", SplitsProcessNameList),
    ("creates default tray config", CreatesDefaultTrayConfig),
    ("serializes tray config as camel case", SerializesTrayConfigAsCamelCase)
};

var failures = 0;
foreach (var (name, body) in tests)
{
    try
    {
        body();
        Console.WriteLine($"PASS {name}");
    }
    catch (Exception ex)
    {
        failures++;
        Console.Error.WriteLine($"FAIL {name}: {ex.Message}");
    }
}

return failures == 0 ? 0 : 1;

static void ParsesSocksEndpointWithoutScheme()
{
    Assert.True(ProxyEndpoint.TryParse("127.0.0.1:10808", "socks5", out var endpoint, out var error), error);
    Assert.Equal("socks5", endpoint!.Scheme);
    Assert.Equal("127.0.0.1", endpoint.Host);
    Assert.Equal(10808, endpoint.Port);
    Assert.Equal("socks5://127.0.0.1:10808", endpoint.ToString());
}

static void ParsesHttpEndpoint()
{
    Assert.True(ProxyEndpoint.TryParse("http://127.0.0.1:10809", "socks5", out var endpoint, out var error), error);
    Assert.Equal("http", endpoint!.Scheme);
    Assert.Equal("127.0.0.1", endpoint.Host);
    Assert.Equal(10809, endpoint.Port);
}

static void RejectsUnsupportedProxyScheme()
{
    Assert.False(ProxyEndpoint.TryParse("ftp://127.0.0.1:21", "socks5", out _, out var error), "ftp should be rejected");
    Assert.Contains("Unsupported proxy scheme", error);
}

static void RejectsUnimplementedProxySchemes()
{
    Assert.False(ProxyEndpoint.TryParse("socks4://127.0.0.1:10808", "socks5", out _, out var socksError), "SOCKS4 is not implemented.");
    Assert.Contains("Use http or socks5", socksError);

    Assert.False(ProxyEndpoint.TryParse("https://127.0.0.1:10809", "socks5", out _, out var httpsError), "HTTPS proxy transport is not implemented.");
    Assert.Contains("Use http or socks5", httpsError);
}

static void NormalizesProcessNames()
{
    Assert.Equal("Antigravity IDE.exe", ProcessNameRules.NormalizeProcessName(" Antigravity IDE "));
    Assert.Equal("node.exe", ProcessNameRules.NormalizeProcessName("node.exe"));
    Assert.Equal(string.Empty, ProcessNameRules.NormalizeProcessName("   "));
}

static void SplitsProcessNameList()
{
    var names = ProcessNameRules.SplitProcessNames("foo;bar.exe;foo.exe;;");
    Assert.Equal(2, names.Count);
    Assert.Equal("bar.exe", names[0]);
    Assert.Equal("foo.exe", names[1]);
}

static void CreatesDefaultTrayConfig()
{
    var config = TrayConfig.CreateDefault();
    Assert.Contains("Antigravity IDE.exe", config.SelectedProcessNames);
    Assert.Contains("language_server_windows_x64.exe", config.SelectedProcessNames);
    Assert.Equal("socks5://127.0.0.1:10808", config.Proxy);
    Assert.Equal((ushort)34010, config.WinDivertReflectionPort);
}

static void SerializesTrayConfigAsCamelCase()
{
    var json = JsonSerializer.Serialize(TrayConfig.CreateDefault(), CoreJson.Options);
    Assert.Contains("\"proxy\"", json);
    Assert.Contains("\"selectedProcessNames\"", json);
    Assert.False(json.Contains("\"SelectedProcessNames\"", StringComparison.Ordinal), "Tray config must use camelCase field names.");
}

internal static class Assert
{
    public static void True(bool condition, string? message = null)
    {
        if (!condition)
        {
            throw new InvalidOperationException(message ?? "Expected true.");
        }
    }

    public static void False(bool condition, string? message = null)
    {
        if (condition)
        {
            throw new InvalidOperationException(message ?? "Expected false.");
        }
    }

    public static void Equal<T>(T expected, T actual)
    {
        if (!EqualityComparer<T>.Default.Equals(expected, actual))
        {
            throw new InvalidOperationException($"Expected '{expected}', got '{actual}'.");
        }
    }

    public static void Contains(string expected, string? actual)
    {
        if (actual?.Contains(expected, StringComparison.Ordinal) != true)
        {
            throw new InvalidOperationException($"Expected '{actual}' to contain '{expected}'.");
        }
    }

    public static void Contains(string expected, IEnumerable<string> values)
    {
        if (!values.Contains(expected, StringComparer.Ordinal))
        {
            throw new InvalidOperationException($"Expected collection to contain '{expected}'.");
        }
    }
}
