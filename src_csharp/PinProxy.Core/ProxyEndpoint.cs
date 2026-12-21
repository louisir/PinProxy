using System.Net;

namespace PinProxy.Core;

public sealed record ProxyEndpoint(string Scheme, string Host, int Port)
{
    private static readonly HashSet<string> SupportedSchemes = new(StringComparer.OrdinalIgnoreCase)
    {
        "http",
        "socks",
        "socks5"
    };

    public bool IsSocks => Scheme.StartsWith("socks", StringComparison.OrdinalIgnoreCase);

    public bool IsHttpLike => Scheme == "http";

    // The reflection listener binds all IPv4 interfaces. An IPv6-only proxy
    // on ::1 can still share its numeric port.
    public bool ConflictsWithReflectionPort(ushort port)
    {
        if (port != Port) return false;
        if (Host.TrimEnd('.').Equals("localhost", StringComparison.OrdinalIgnoreCase)) return true;
        if (!IPAddress.TryParse(Host, out var address)) return false;
        if (address.IsIPv4MappedToIPv6) address = address.MapToIPv4();
        return address.AddressFamily == System.Net.Sockets.AddressFamily.InterNetwork && IPAddress.IsLoopback(address);
    }

    public override string ToString()
    {
        var host = Host.Contains(':') && !Host.StartsWith('[') ? $"[{Host}]" : Host;
        return $"{Scheme}://{host}:{Port}";
    }

    public static bool TryParse(
        string? value,
        string defaultScheme,
        out ProxyEndpoint? endpoint,
        out string? error)
    {
        endpoint = null;
        error = null;

        if (string.IsNullOrWhiteSpace(value))
        {
            error = "Proxy endpoint is empty.";
            return false;
        }

        var normalized = value.Trim();
        if (!normalized.Contains("://", StringComparison.Ordinal))
        {
            normalized = $"{defaultScheme}://{normalized}";
        }

        var authority = normalized[(normalized.IndexOf("://", StringComparison.Ordinal) + 3)..];
        if (authority.IndexOfAny(['/', '\\', '@', '#', '?']) >= 0 ||
            authority.Any(c => char.IsWhiteSpace(c) || char.IsControl(c)) ||
            !Uri.TryCreate(normalized, UriKind.Absolute, out var uri))
        {
            error = "Expected host:port without credentials, path or query.";
            return false;
        }

        var scheme = NormalizeScheme(uri.Scheme);
        if (!SupportedSchemes.Contains(scheme))
        {
            error = $"Unsupported proxy scheme '{uri.Scheme}'. Use http or socks5.";
            return false;
        }

        if (uri.HostNameType is not (UriHostNameType.Dns or UriHostNameType.IPv4 or UriHostNameType.IPv6))
        {
            error = $"Proxy endpoint is missing a host: {value}";
            return false;
        }

        if (IPAddress.TryParse(uri.DnsSafeHost, out var ip))
        {
            if (ip.IsIPv4MappedToIPv6) ip = ip.MapToIPv4();
            if (ip.Equals(IPAddress.Any) || ip.Equals(IPAddress.IPv6Any) || ip.Equals(IPAddress.Broadcast))
            {
                error = "请输入有效的上游代理地址，例如 127.0.0.1。";
                return false;
            }
        }

        var colon = authority.LastIndexOf(':');
        if (colon <= 0 || authority.Length - colon - 1 > 5 ||
            !ushort.TryParse(authority.AsSpan(colon + 1), System.Globalization.NumberStyles.None,
                System.Globalization.CultureInfo.InvariantCulture, out var port) || port == 0 || port != uri.Port)
        {
            error = $"Proxy endpoint is missing a valid port: {value}";
            return false;
        }

        endpoint = new ProxyEndpoint(scheme, uri.DnsSafeHost, port);
        return true;
    }

    private static string NormalizeScheme(string scheme)
    {
        return scheme.Equals("socks", StringComparison.OrdinalIgnoreCase)
            ? "socks5"
            : scheme.ToLowerInvariant();
    }
}
