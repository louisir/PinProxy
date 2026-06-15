using System.Collections.Concurrent;

namespace AntigravityRedirector.WinDivert;

internal sealed class FlowMap
{
    private readonly ConcurrentDictionary<FlowTuple, FlowMapping> _byOriginalTuple = new();
    private readonly ConcurrentDictionary<AcceptedKey, FlowMapping> _byAcceptedPeer = new();

    public FlowMapping AddOrUpdate(FlowTuple originalTuple, ProcessOwner owner)
    {
        var mapping = new FlowMapping(originalTuple, owner, DateTimeOffset.UtcNow);
        _byOriginalTuple[originalTuple] = mapping;
        _byAcceptedPeer[new AcceptedKey(originalTuple.DestinationAddress, originalTuple.SourcePort)] = mapping;
        return mapping;
    }

    public bool TryGetOriginal(FlowTuple originalTuple, out FlowMapping mapping)
    {
        return _byOriginalTuple.TryGetValue(originalTuple, out mapping!);
    }

    public bool TryGetAcceptedPeer(uint remoteAddress, ushort remotePort, out FlowMapping mapping)
    {
        return _byAcceptedPeer.TryGetValue(new AcceptedKey(remoteAddress, remotePort), out mapping!);
    }

    public void Sweep(TimeSpan maxAge)
    {
        var cutoff = DateTimeOffset.UtcNow - maxAge;
        foreach (var (tuple, mapping) in _byOriginalTuple)
        {
            if (mapping.CreatedAt >= cutoff)
            {
                continue;
            }

            _byOriginalTuple.TryRemove(tuple, out _);
            _byAcceptedPeer.TryRemove(new AcceptedKey(tuple.DestinationAddress, tuple.SourcePort), out _);
        }
    }

    private readonly record struct AcceptedKey(uint RemoteAddress, ushort RemotePort);
}

internal sealed record FlowMapping(FlowTuple OriginalTuple, ProcessOwner Owner, DateTimeOffset CreatedAt)
{
    public uint ClientAddress => OriginalTuple.SourceAddress;

    public ushort ClientPort => OriginalTuple.SourcePort;

    public uint RemoteAddress => OriginalTuple.DestinationAddress;

    public ushort RemotePort => OriginalTuple.DestinationPort;
}
