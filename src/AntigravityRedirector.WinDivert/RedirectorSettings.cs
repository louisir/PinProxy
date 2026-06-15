using AntigravityRedirector.Core;

namespace AntigravityRedirector.WinDivert;

internal sealed record RedirectorSettings(
    ProxyEndpoint Proxy,
    IReadOnlyCollection<string> SelectedProcessNames,
    ushort ReflectionPort,
    BackendLog Log);
