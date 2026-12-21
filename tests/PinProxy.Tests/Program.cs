using PinProxy.Core;
using PinProxy.Tray;
using System.Diagnostics;
using System.Text.Json;

if (args is ["--job-test-child"])
{
    Thread.Sleep(TimeSpan.FromSeconds(15));
    return 0;
}

var tests = new (string Name, Action Body)[]
{
    ("closes a background test child when the tray job closes", ClosesJobChild),
    ("parses socks endpoint without scheme", ParsesSocksEndpointWithoutScheme),
    ("parses http endpoint", ParsesHttpEndpoint),
    ("round-trips bracketed proxy hosts", RoundTripsProxyHost),
    ("rejects invalid proxy endpoints", RejectsInvalidEndpoints),
    ("detects local IPv4 proxy and reflection listener conflicts", ChecksPortConflicts),
    ("rejects unsupported proxy scheme", RejectsUnsupportedProxyScheme),
    ("rejects advertised but unimplemented proxy schemes", RejectsUnimplementedProxySchemes),
    ("normalizes process names", NormalizesProcessNames),
    ("splits process name list", SplitsProcessNameList),
    ("selects names from quoted paths and removes duplicates", ParsesQuotedPaths),
    ("rejects invalid and always-direct names as a batch", RejectsInvalidSelections),
    ("keeps checked processes during search and refresh", PreservesDraftSelection),
    ("normalizes config, skips excluded entries and never starts empty", NormalizesConfig),
    ("saves, restores and clears multiple names on disk", PersistsSelections),
    ("creates default tray config", CreatesDefaultTrayConfig),
    ("serializes tray config as camel case", SerializesTrayConfigAsCamelCase)
};

var failures = 0;
foreach (var (name, body) in tests.Concat(BackendTests.Cases))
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

static void ClosesJobChild()
{
    var info = new ProcessStartInfo(Environment.ProcessPath!) { UseShellExecute = false, CreateNoWindow = true };
    if (Path.GetFileNameWithoutExtension(info.FileName).Equals("dotnet", StringComparison.OrdinalIgnoreCase))
    {
        info.ArgumentList.Add(typeof(Assert).Assembly.Location);
    }
    info.ArgumentList.Add("--job-test-child");
    using var process = Process.Start(info)!;
    try
    {
        using (var job = new BackendJob())
        {
            job.Attach(process);
            Assert.False(process.WaitForExit(300));
        }

        Assert.True(process.WaitForExit(3000));
    }
    finally
    {
        if (!process.HasExited)
        {
            process.Kill();
            process.WaitForExit();
        }
    }
}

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

static void RoundTripsProxyHost()
{
    Assert.True(ProxyEndpoint.TryParse("socks://[::1]:1080", "socks5", out var endpoint, out var error), error);
    Assert.Equal("::1", endpoint!.Host);
    Assert.Equal("socks5://[::1]:1080", endpoint.ToString());
}

static void RejectsInvalidEndpoints()
{
    foreach (var endpoint in new[]
    {
        "", "http://host", "http://host:", "http://host:80/path", "host:1080#fragment",
        "host:80?query", "host:0", "host:65536", "host:123abc", "user:password@host:1080", "host:\n1080",
        "0.0.0.0:1080", "255.255.255.255:1080", "http://[::]:80", "http://[::ffff:0.0.0.0]:80"
    })
    {
        Assert.False(ProxyEndpoint.TryParse(endpoint, "socks5", out _, out _), endpoint);
    }
}

static void ChecksPortConflicts()
{
    foreach (var host in new[] { "LOCALHOST", "localhost.", "127.0.0.1", "127.0.0.2", "[::ffff:127.0.0.1]" })
    {
        Assert.True(ProxyEndpoint.TryParse($"{host}:34010", "socks5", out var endpoint, out var error), error);
        Assert.True(endpoint!.ConflictsWithReflectionPort(34010), host);
        Assert.False(endpoint.ConflictsWithReflectionPort(34011));
    }

    Assert.False(new ProxyEndpoint("http", "::1", 34010).ConflictsWithReflectionPort(34010));
    Assert.False(new ProxyEndpoint("http", "203.0.113.10", 34010).ConflictsWithReflectionPort(34010));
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
    Assert.Equal("My Editor.exe", ProcessNameRules.NormalizeProcessName(" My Editor "));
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

static void ParsesQuotedPaths()
{
    const string input = """  "C:\Program Files\My App.exe" ; MY APP ; 另一个 ; C:/tools/helper.EXE ; helper ; """;
    Assert.True(ProcessNameRules.TryParseSelection(input, out var names, out var error), error);
    Assert.Equal(3, names.Length);
    Assert.Contains("My App.exe", names);
    Assert.Contains("另一个.exe", names);
    Assert.Contains("helper.EXE", names);
}

static void RejectsInvalidSelections()
{
    foreach (var name in new[] { "  ; ", "ok;*", "a:bad", ".exe", @"C:\folder\", "a\nb", "a\"b", "ok;PinProxy", "ok;PinProxy.WinDivert.EXE", "XRAY", @"C:\apps\v2rayN.exe" })
    {
        Assert.False(ProcessNameRules.TryParseSelection(name, out var names, out var error), name);
        Assert.Equal(0, names.Length);
        Assert.True(!string.IsNullOrWhiteSpace(error));
    }
}

static void PreservesDraftSelection()
{
    var original = new List<string> { "Idle App.exe" };
    var draft = new ProcessSelection(original);
    draft.Refresh(["App.exe", "APP.EXE", "another", "sing-box", "PinProxy"]);
    Assert.Equal(3, draft.Filter("").Count());
    var app = draft.Filter("app").Single(item => item.Instances > 0);
    Assert.Equal(2, app.Instances);
    draft.SetChecked(app.Name, true);
    draft.SetChecked(draft.Filter("OTHER").Single().Name, true);
    draft.Refresh(["unrelated"]);
    Assert.Equal(3, draft.Filter("").Count(item => item.Selected && item.Instances == 0));
    Assert.Equal(3, draft.Filter("", selectedOnly: true).Count());
    Assert.Equal(0, draft.Filter("unrelated", selectedOnly: true).Count());
    draft.SetChecked("IDLE APP", false);
    Assert.True(draft.TryAdd("app;new;extra.exe", out var error), error);
    Assert.Equal(4, draft.Selected.Count);
    Assert.False(draft.TryAdd("should-not-be-added;pinproxy.exe", out _));
    Assert.Equal(4, draft.Selected.Count);
    draft.Clear();
    Assert.Equal(0, draft.Selected.Count);
    Assert.Equal(1, original.Count);
}

static void NormalizesConfig()
{
    var config = new TrayConfig
    {
        SelectedProcessNames = ["foo", "FOO.exe", "bar", "Bad;Other", "xray", "PinProxy.WinDivert", "", null!],
        AutoStartWinDivertBackend = true
    };
    var copy = JsonSerializer.Deserialize<TrayConfig>(JsonSerializer.Serialize(config, CoreJson.Options), CoreJson.Options)!;
    copy.Normalize();
    Assert.Equal("bar.exe;foo.exe", string.Join(';', copy.SelectedProcessNames));
    Assert.True(copy.ShouldAutoStart());
    copy.SelectedProcessNames = null!;
    copy.Normalize();
    Assert.False(copy.ShouldAutoStart());
}

static void CreatesDefaultTrayConfig()
{
    var config = TrayConfig.CreateDefault();
    Assert.Equal(0, config.SelectedProcessNames.Count);
    Assert.False(config.AutoStartWinDivertBackend);
    Assert.False(config.ShouldAutoStart());
    Assert.Equal("socks5://127.0.0.1:10808", config.Proxy);
    Assert.Equal((ushort)34010, config.WinDivertReflectionPort);
}

static void PersistsSelections()
{
    var directory = Directory.CreateTempSubdirectory("PinProxy.Tests-");
    var path = Path.Combine(directory.FullName, TrayConfigStore.FileName);
    try
    {
        var config = TrayConfigStore.Load(path);
        Assert.Equal(0, config.SelectedProcessNames.Count);
        config.SelectedProcessNames = ["Web Browser", "应用.exe", "WEB BROWSER.EXE", "sing-box"];
        config.AutoStartWinDivertBackend = true;
        TrayConfigStore.Save(config, path);
        var saved = TrayConfigStore.Load(path);
        Assert.True(saved.ShouldAutoStart());
        Assert.Equal(2, saved.SelectedProcessNames.Count);
        Assert.Contains("Web Browser.exe", saved.SelectedProcessNames);
        Assert.Contains("应用.exe", saved.SelectedProcessNames);
        saved.SelectedProcessNames.Clear();
        TrayConfigStore.Save(saved, path);
        Assert.False(TrayConfigStore.Load(path).ShouldAutoStart());
        Assert.Equal(1, directory.GetFiles().Length);
    }
    finally
    {
        File.Delete(path);
        directory.Delete();
    }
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
