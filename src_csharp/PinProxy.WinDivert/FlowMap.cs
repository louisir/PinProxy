namespace PinProxy.WinDivert;

// Reflection replaces the destination port with the listener port. Preserve a
// unique peer port on that leg, even when two original tuples differ only by
// destination port. Both indexes must change atomically with relay admission.
internal sealed class FlowMap
{
    private readonly object _gate = new();
    private readonly Dictionary<FlowTuple, FlowMapping> _originals = [];
    private readonly Dictionary<AcceptedKey, FlowMapping> _peers = [];

    public FlowMapping? Open(FlowTuple tuple, ProcessOwner owner, uint sequence)
    {
        if (tuple.SourcePort == 0)
        {
            return null;
        }

        lock (_gate)
        {
            if (_originals.TryGetValue(tuple, out var existing))
            {
                if (existing.Owner == owner && existing.InitialSequence == sequence && !existing.Closed)
                {
                    existing.LastSeen = Environment.TickCount64;
                    return existing;
                }

                Retire(tuple);
            }

            var port = tuple.SourcePort;
            do
            {
                var key = new AcceptedKey(tuple.SourceAddress, tuple.DestinationAddress, port);
                if (!_peers.ContainsKey(key))
                {
                    var mapping = new FlowMapping(tuple, owner, sequence, port);
                    _originals.Add(tuple, mapping);
                    _peers.Add(key, mapping);
                    return mapping;
                }

                port = port == ushort.MaxValue ? (ushort)1 : (ushort)(port + 1);
            } while (port != tuple.SourcePort);

            return null;
        }
    }

    // Keep the old peer reserved for delayed FIN/RST packets. They must never
    // be translated to a new owner of the same original tuple.
    public void Retire(FlowTuple tuple)
    {
        lock (_gate)
        {
            if (_originals.Remove(tuple, out var old))
            {
                _ = old.Retired.CancelAsync();
            }
        }
    }

    public bool TryGetOriginal(FlowTuple tuple, out FlowMapping mapping)
    {
        lock (_gate)
        {
            if (!_originals.TryGetValue(tuple, out mapping!))
            {
                return false;
            }

            mapping.LastSeen = Environment.TickCount64;
            return true;
        }
    }

    public bool TryGetPeer(AcceptedKey key, out FlowMapping mapping)
    {
        lock (_gate)
        {
            if (!_peers.TryGetValue(key, out mapping!))
            {
                return false;
            }

            mapping.LastSeen = Environment.TickCount64;
            return true;
        }
    }

    public bool TryClaim(AcceptedKey key, out FlowMapping mapping)
    {
        lock (_gate)
        {
            if (!_peers.TryGetValue(key, out mapping!) || mapping.Active || mapping.Closed ||
                mapping.Retired.IsCancellationRequested)
            {
                return false;
            }

            mapping.Active = true;
            return true;
        }
    }

    public void Release(FlowMapping mapping)
    {
        lock (_gate)
        {
            mapping.Active = false;
            mapping.Closed = true;
            mapping.LastSeen = Environment.TickCount64;
        }
    }

    public void Sweep(TimeSpan maxIdle)
    {
        var cutoff = Environment.TickCount64 - (long)maxIdle.TotalMilliseconds;
        lock (_gate)
        {
            foreach (var (key, mapping) in _peers)
            {
                if (mapping.Active || mapping.LastSeen > cutoff)
                {
                    continue;
                }

                _peers.Remove(key);
                if (!mapping.Retired.IsCancellationRequested)
                {
                    _originals.Remove(mapping.OriginalTuple);
                }

                mapping.Retired.Dispose();
            }
        }
    }
}

internal readonly record struct AcceptedKey(uint LocalAddress, uint PeerAddress, ushort PeerPort);

internal sealed class FlowMapping(FlowTuple tuple, ProcessOwner owner, uint initialSequence, ushort peerPort)
{
    public FlowTuple OriginalTuple { get; } = tuple;
    public ProcessOwner Owner { get; } = owner;
    public uint InitialSequence { get; } = initialSequence;
    public ushort PeerPort { get; } = peerPort;
    public uint ClientAddress => OriginalTuple.SourceAddress;
    public ushort ClientPort => OriginalTuple.SourcePort;
    public uint RemoteAddress => OriginalTuple.DestinationAddress;
    public ushort RemotePort => OriginalTuple.DestinationPort;
    public CancellationTokenSource Retired { get; } = new();
    public long LastSeen { get; set; } = Environment.TickCount64;
    public bool Active { get; set; }
    public bool Closed { get; set; }
}
