using System.Buffers.Binary;
using System.Text;
using PinProxy.Core;
using PinProxy.WinDivert;

internal static class BackendTests
{
    public static readonly (string Name, Action Body)[] Cases =
    [
        ("guards CLI dry run and reads the tray startup and stop events", ParsesOptions),
        ("dry run never signals readiness or accepts a local listener conflict", DryRunReadiness),
        ("rotates tray logs and keeps running if the archive is locked", RotatesLog),
        ("resolves the live TCP owner by all four endpoint fields", FindsOwner),
        ("checks IPv4/TCP lengths and skips fragments", ChecksHeaders),
        ("reflects two selected processes without mixing source ports", ReflectsMultiple),
        ("loopback reply filter and reverse injection preserve the original interface", ChecksLoopback),
        ("bypasses unselected, unknown, excluded and local traffic", BypassesUnselected),
        ("fresh SYN rechecks the owner and retires stale replies", RechecksOwner),
        ("admits each reflected connection once and keeps active relays", ChecksLifetime),
        ("handles IPv6 upstream with IPv4 destination on same port", ChecksProxyAddress),
        ("SOCKS5 requests the original destination and handles a domain reply", Socks5Handshake),
        ("SOCKS5 rejects an empty domain in a success response", EmptyDomain),
        ("HTTP CONNECT preserves tunneled bytes and rejects invalid status", HttpHandshake),
        ("TCP half-close allows a delayed response", HalfClose)
    ];

    private const ushort ReflectionPort = 34010;
    private static readonly FlowTuple Original = new(0xC0A80101, 51000, 0xCB007109, 443);
    private static readonly ProcessOwner Selected = new(101, "Editor.EXE");
    private static readonly ProcessOwner Other = new(102, "Browser.exe");

    private static RedirectorSettings Settings(BackendLog log) =>
        new(new ProxyEndpoint("socks5", "127.0.0.1", 10808), ["editor.exe", "Browser.exe"], ReflectionPort, log);

    private static void ParsesOptions()
    {
        var options = BackendOptions.Parse(["--processes", "--dry-run"]);
        Assert.True(options.Errors.Count > 0 && options.DryRun);
        options = BackendOptions.Parse(["--processes=My App;Browser", "--stop-event", @"Local\Test",
            "--ready-event", @"Local\Ready", "--dry-run"]);
        Assert.Equal(0, options.Errors.Count);
        Assert.Equal(@"Local\Test", options.StopEvent);
        Assert.Equal(@"Local\Ready", options.ReadyEvent);
        Assert.Equal("My App;Browser", options.Processes);
        Assert.True(BackendOptions.Parse(["--proxy-port", "+80"]).Errors.Count > 0);
        Assert.True(BackendOptions.Parse(["--ready-event="]).Errors.Count > 0);
        Assert.True(BackendOptions.Parse(["--ready-event", "--dry-run"]).Errors.Count > 0);
    }

    private static void DryRunReadiness()
    {
        var name = $@"Local\PinProxyTestReady_{Guid.NewGuid():N}";
        using var signal = new EventWaitHandle(false, EventResetMode.ManualReset, name);
        var original = Console.Error;
        using var errors = new StringWriter();
        try
        {
            Console.SetError(errors);
            foreach (var (proxy, expected) in new[] { ("127.0.0.1:10808", 0), ("localhost:34010", 2) })
            {
                var result = PinProxy.WinDivert.Program.Main(
                    ["--dry-run", "--processes=test", "--ready-event", name, "--proxy", proxy]).GetAwaiter().GetResult();
                Assert.Equal(expected, result);
                Assert.False(signal.WaitOne(0));
            }

            Assert.Contains("same IPv4 port", errors.ToString());
        }
        finally
        {
            Console.SetError(original);
        }
    }

    private static void RotatesLog()
    {
        var directory = Directory.CreateTempSubdirectory("PinProxy.LogTest-");
        var path = Path.Combine(directory.FullName, "test.log");
        var original = Console.Error;
        using var errors = new StringWriter();
        try
        {
            Console.SetError(errors);
            using (var log = new BackendLog(path, rotateAt: 1))
            {
                log.Info("first");
                log.Info("second");
                Assert.Contains("first", File.ReadAllText(path + ".1"));
                using var locked = new FileStream(path + ".1", FileMode.Open, FileAccess.Read, FileShare.None);
                log.Warn("rotation fails");
                log.Info("still running");
            }

            Assert.Contains("Log file disabled", errors.ToString());
            Assert.Contains("second", File.ReadAllText(path));
        }
        finally
        {
            Console.SetError(original);
            File.Delete(path);
            File.Delete(path + ".1");
            directory.Delete();
        }
    }

    private static void FindsOwner()
    {
        // Native DWORD fields are little endian. IPs/ports are network order.
        byte[] table =
        [
            2, 0, 0, 0,
            11, 0, 0, 0, 192, 168, 1, 1, 199, 56, 0, 0, 203, 0, 113, 9, 1, 187, 0, 0, 100, 0, 0, 0,
            3, 0, 0, 0, 192, 168, 1, 1, 199, 56, 0, 0, 203, 0, 113, 9, 1, 187, 0, 0, 101, 0, 0, 0
        ];
        Assert.Equal(101, TcpOwnerResolver.FindProcessId(table, Original));
        Assert.Equal(0, TcpOwnerResolver.FindProcessId(table, Original with { SourceAddress = 1 }));
        Assert.Equal(0, TcpOwnerResolver.FindProcessId(table, Original with { DestinationAddress = 1 }));
        Assert.Equal(0, TcpOwnerResolver.FindProcessId(table, Original with { SourcePort = 1 }));
        Assert.Equal(0, TcpOwnerResolver.FindProcessId(table, Original with { DestinationPort = 1 }));
    }

    private static byte[] PacketHeader()
    {
        var buffer = new byte[40];
        buffer[0] = 0x45;
        buffer[3] = 40;
        buffer[9] = 6;
        buffer[32] = 0x50;
        return buffer;
    }

    private static void ChecksHeaders()
    {
        var bytes = PacketHeader();
        Assert.False(Ipv4TcpPacket.TryParse(bytes, 41, out _));
        bytes[6] = 0x20;
        Assert.False(Ipv4TcpPacket.TryParse(bytes, 40, out _));
        bytes[6] = 0;
        bytes[32] = 0x40;
        Assert.False(Ipv4TcpPacket.TryParse(bytes, 40, out _));
        bytes[32] = 0x60;
        Assert.False(Ipv4TcpPacket.TryParse(bytes, 40, out _));
    }

    private static FlowTuple Send(TcpRedirector redirector, FlowTuple tuple, PacketAction expected,
        byte flags = 2, uint sequence = 100, uint network = 42)
    {
        var bytes = PacketHeader();
        bytes[33] = flags;
        BinaryPrimitives.WriteUInt32BigEndian(bytes.AsSpan(24), sequence);
        Assert.True(Ipv4TcpPacket.TryParse(bytes, 40, out var packet));
        packet!.SourceAddress = tuple.SourceAddress;
        packet.SourcePort = tuple.SourcePort;
        packet.DestinationAddress = tuple.DestinationAddress;
        packet.DestinationPort = tuple.DestinationPort;
        var isReply = tuple.SourceAddress == 0x7F000001;
        var address = new WinDivertAddress { Outbound = true, IfIdx = isReply ? 1 : network, SubIfIdx = isReply ? 0 : network + 1 };
        Assert.Equal(expected, redirector.Rewrite(packet, ref address));
        Assert.Equal(!isReply || expected != PacketAction.Reflect, address.Outbound);
        if (isReply && expected == PacketAction.Reflect)
        {
            Assert.Equal(network, address.IfIdx);
            Assert.Equal(network + 1, address.SubIfIdx);
        }
        if (expected == PacketAction.Pass)
        {
            Assert.Equal(tuple, packet.Tuple);
        }

        return packet.Tuple;
    }

    private static void ReflectsMultiple()
    {
        using var log = new BackendLog(null);
        var second = Original with { DestinationPort = 80 };
        var router = new TcpRedirector(Settings(log), flow => flow == Original ? Selected : Other);
        var firstPeer = Send(router, Original, PacketAction.Reflect);
        Assert.Equal(new FlowTuple(0x7F000002, Original.SourcePort, 0x7F000001, ReflectionPort), firstPeer);
        var secondPeer = Send(router, second, PacketAction.Reflect);
        Assert.True(firstPeer.SourcePort != secondPeer.SourcePort);
        Assert.Equal(secondPeer, Send(router, second, PacketAction.Reflect));
        Assert.Equal(firstPeer, Send(router, Original, PacketAction.Reflect, 0x10));
        Assert.Equal(Original.Reverse(), Send(router, firstPeer.Reverse(), PacketAction.Reflect, 0x12));
        Assert.Equal(second.Reverse(), Send(router, secondPeer.Reverse(), PacketAction.Reflect, 0x12));
        Send(router, firstPeer.Reverse() with { SourceAddress = 0xC0A80102 }, PacketAction.Pass, 0x12);
    }

    private static void ChecksLoopback()
    {
        Assert.Equal("outbound and ip and tcp and (!loopback or (loopback and ip.SrcAddr == 127.0.0.1 and ip.DstAddr == 127.0.0.2 and tcp.SrcPort == 34123))",
            TcpRedirector.CaptureFilter(34123));
        using var log = new BackendLog(null);
        var router = new TcpRedirector(Settings(log), _ => Selected);
        var other = Original with { SourceAddress = 0xC0A80103, DestinationAddress = 0xCB007108 };
        var first = Send(router, Original, PacketAction.Reflect, network: 5);
        var next = Send(router, other, PacketAction.Reflect, network: 8);
        Assert.True(first.SourcePort != next.SourcePort);
        Assert.Equal(Original.Reverse(), Send(router, first.Reverse(), PacketAction.Reflect, 0x12, network: 5));
        Assert.Equal(other.Reverse(), Send(router, next.Reverse(), PacketAction.Reflect, 0x12, network: 8));
        Send(router, first.Reverse() with { DestinationAddress = 0x7F000003 }, PacketAction.Pass, 0x12);
    }

    private static void BypassesUnselected()
    {
        using var log = new BackendLog(null);
        ProcessOwner? owner = null;
        var settings = Settings(log) with { SelectedProcessNames = ["editor.exe", "xray.exe", "PinProxy.exe"] };
        var router = new TcpRedirector(settings, _ => owner);
        Send(router, Original, PacketAction.Pass);
        owner = new ProcessOwner(100, "OtherEditor.exe");
        Send(router, Original, PacketAction.Pass);
        owner = new ProcessOwner(Environment.ProcessId, "editor.exe");
        Send(router, Original, PacketAction.Pass);
        owner = new ProcessOwner(100, "xray.exe");
        Send(router, Original, PacketAction.Pass);
        owner = new ProcessOwner(100, "PinProxy.exe");
        Send(router, Original, PacketAction.Pass);
        owner = Selected;
        Send(router, Original with { SourcePort = ReflectionPort }, PacketAction.Reflect);
        Send(router, Original with { SourcePort = 0 }, PacketAction.Pass);
        Send(router, Original with { DestinationPort = 0 }, PacketAction.Pass);
        Send(router, Original, PacketAction.Pass, 0x10);
        foreach (var ip in new uint[] { 0x7F000001, 0xC0A80101, 0x0A000001, 0xAC100001, 0xA9FE0001, 0xE0000001 })
        {
            Send(router, Original with { DestinationAddress = ip }, PacketAction.Pass);
        }
    }

    private static void RechecksOwner()
    {
        using var log = new BackendLog(null);
        var owner = Selected;
        var router = new TcpRedirector(Settings(log), _ => owner);
        var old = Send(router, Original, PacketAction.Reflect);
        owner = new ProcessOwner(103, "Unselected.exe");
        Send(router, Original, PacketAction.Pass);
        Send(router, Original, PacketAction.Pass, 0x10);
        owner = Other;
        var current = Send(router, Original, PacketAction.Reflect);
        Assert.True(old.SourcePort != current.SourcePort);
        Send(router, old.Reverse(), PacketAction.Drop, 0x10);
        var newer = Send(router, Original, PacketAction.Reflect, sequence: 200);
        Assert.True(newer.SourcePort != current.SourcePort);
        Assert.Equal(Original.Reverse(), Send(router, newer.Reverse(), PacketAction.Reflect, 0x10));
    }

    private static void ChecksLifetime()
    {
        var flows = new FlowMap();
        var mapping = flows.Open(Original, Selected, 1, 42, 43)!;
        var key = new AcceptedKey(0x7F000001, 0x7F000002, mapping.PeerPort);
        Assert.False(flows.TryClaim(key with { LocalAddress = 0xC0A80102 }, out _));
        var claims = 0;
        Parallel.For(0, 16, _index =>
        {
            if (flows.TryClaim(key, out _))
            {
                Interlocked.Increment(ref claims);
            }
        });
        Assert.Equal(1, claims);
        flows.Sweep(TimeSpan.Zero);
        Assert.True(flows.TryGetOriginal(Original, out _));
        flows.Release(mapping);
        Assert.False(flows.TryClaim(key, out _));
        flows.Sweep(TimeSpan.Zero);
        Assert.False(flows.TryGetOriginal(Original, out _));
        Assert.False(flows.TryGetPeer(key, out _));
    }

    private static void ChecksProxyAddress()
    {
        using var log = new BackendLog(null);
        var settings = Settings(log) with { Proxy = new("http", "203.0.113.9", 443) };
        Send(new TcpRedirector(settings, _ => Selected), Original, PacketAction.Pass);
        settings = settings with { Proxy = new("http", "::1", 443) };
        Send(new TcpRedirector(settings, _ => Selected), Original, PacketAction.Reflect);
    }

    private static void Socks5Handshake()
    {
        var mapping = new FlowMapping(Original, Selected, 1, 51001);
        using var proxy = new DuplexBuffer([5, 0, 5, 0, 0, 3, 2, 65, 66, 0, 80, 88]);
        UpstreamProxyConnector.ConnectSocks5Async(proxy, mapping, default).GetAwaiter().GetResult();
        byte[] request = [5, 1, 0, 5, 1, 0, 1, 203, 0, 113, 9, 1, 187];
        Assert.True(proxy.Output.ToArray().SequenceEqual(request));
        Assert.Equal(88, proxy.ReadByte());
    }

    private static void EmptyDomain()
    {
        var mapping = new FlowMapping(Original, Selected, 1, 51001);
        using var proxy = new DuplexBuffer([5, 0, 5, 0, 0, 3, 0, 0, 80]);
        try
        {
            UpstreamProxyConnector.ConnectSocks5Async(proxy, mapping, default).GetAwaiter().GetResult();
        }
        catch (InvalidOperationException ex)
        {
            Assert.Contains("empty domain", ex.Message);
            return;
        }
        throw new Exception("SOCKS5 accepted an empty domain.");
    }

    private static void HttpHandshake()
    {
        var mapping = new FlowMapping(Original, Selected, 1, 51001);
        using var proxy = new DuplexBuffer("HTTP/1.1 200 OK\r\n\r\nX"u8.ToArray());
        UpstreamProxyConnector.ConnectHttpAsync(proxy, mapping, default).GetAwaiter().GetResult();
        Assert.Contains("CONNECT 203.0.113.9:443 HTTP/1.1\r\n", Encoding.ASCII.GetString(proxy.Output.ToArray()));
        Assert.Equal(88, proxy.ReadByte());
        using var bad = new DuplexBuffer("HTTP/1.1 2bad\r\n\r\n"u8.ToArray());
        try
        {
            UpstreamProxyConnector.ConnectHttpAsync(bad, mapping, default).GetAwaiter().GetResult();
        }
        catch (InvalidOperationException)
        {
            return;
        }

        throw new Exception("Invalid HTTP response was accepted.");
    }

    private static void HalfClose()
    {
        using var client = new DuplexBuffer("request"u8.ToArray());
        var response = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        using var upstream = new DuplexBuffer("response"u8.ToArray(), response.Task);
        var clientClosed = false;
        var upstreamClosed = false;
        var relay = TransparentTcpRelay.RelayBothWaysAsync(client, upstream,
            () => clientClosed = true, () => upstreamClosed = true, default);
        Assert.True(upstreamClosed && !clientClosed && !relay.IsCompleted);
        response.SetResult();
        relay.WaitAsync(TimeSpan.FromSeconds(3)).GetAwaiter().GetResult();
        Assert.True(clientClosed);
        Assert.Equal("request", Encoding.ASCII.GetString(upstream.Output.ToArray()));
        Assert.Equal("response", Encoding.ASCII.GetString(client.Output.ToArray()));
    }

    // A full duplex stream with independent read and write buffers. These tests
    // exercise the production protocol/relay paths without opening a socket.
    private sealed class DuplexBuffer(byte[] input, Task? wait = null) : Stream
    {
        private readonly MemoryStream _input = new(input);
        public MemoryStream Output { get; } = new();
        public override bool CanRead => true;
        public override bool CanWrite => true;
        public override bool CanSeek => false;
        public override long Length => throw new NotSupportedException();
        public override long Position { get => throw new NotSupportedException(); set => throw new NotSupportedException(); }
        public override void Flush() { }
        public override long Seek(long offset, SeekOrigin origin) => throw new NotSupportedException();
        public override void SetLength(long value) => throw new NotSupportedException();
        public override int Read(byte[] buffer, int offset, int count) => _input.Read(buffer, offset, count);
        public override void Write(byte[] buffer, int offset, int count) => Output.Write(buffer, offset, count);
        public override ValueTask WriteAsync(ReadOnlyMemory<byte> buffer, CancellationToken token = default)
            => Output.WriteAsync(buffer, token);
        public override async ValueTask<int> ReadAsync(Memory<byte> buffer, CancellationToken token = default)
        {
            if (wait is not null)
            {
                await wait.WaitAsync(token);
            }

            return await _input.ReadAsync(buffer, token);
        }
    }
}
