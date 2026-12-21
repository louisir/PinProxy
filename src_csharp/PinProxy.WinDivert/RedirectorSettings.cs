using PinProxy.Core;

namespace PinProxy.WinDivert;

internal sealed record RedirectorSettings(
    ProxyEndpoint Proxy,
    IReadOnlyCollection<string> SelectedProcessNames,
    ushort ReflectionPort,
    BackendLog Log);
