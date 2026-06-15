namespace AntigravityRedirector.Core;

public sealed record ProxyEndpoint(string Scheme, string Host, int Port)
{
    private static readonly HashSet<string> SupportedSchemes = new(StringComparer.OrdinalIgnoreCase)
    {
        "http",
        "socks",
        "socks5"
    };

    public bool IsSocks => Scheme.StartsWith("socks", StringComparison.OrdinalIgnoreCase);

    public bool IsHttpLike => Scheme is "http" or "https";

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
            return true;
        }

        var normalized = value.Trim();
        if (!normalized.Contains("://", StringComparison.Ordinal))
        {
            normalized = $"{defaultScheme}://{normalized}";
        }

        if (!Uri.TryCreate(normalized, UriKind.Absolute, out var uri))
        {
            error = $"Invalid proxy endpoint: {value}";
            return false;
        }

        var scheme = NormalizeScheme(uri.Scheme);
        if (!SupportedSchemes.Contains(scheme))
        {
            error = $"Unsupported proxy scheme '{uri.Scheme}'. Use http or socks5.";
            return false;
        }

        if (string.IsNullOrWhiteSpace(uri.Host))
        {
            error = $"Proxy endpoint is missing a host: {value}";
            return false;
        }

        if (uri.Port <= 0 || uri.Port > 65535)
        {
            error = $"Proxy endpoint is missing a valid port: {value}";
            return false;
        }

        endpoint = new ProxyEndpoint(scheme, uri.Host, uri.Port);
        return true;
    }

    private static string NormalizeScheme(string scheme)
    {
        return scheme.Equals("socks", StringComparison.OrdinalIgnoreCase)
            ? "socks5"
            : scheme.ToLowerInvariant();
    }
}
