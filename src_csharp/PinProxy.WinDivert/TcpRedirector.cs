using System.ComponentModel;
using System.Net;
using System.Net.Sockets;
using PinProxy.Core;

namespace PinProxy.WinDivert;

internal enum PacketAction { Pass, Reflect, Drop }

internal sealed class TcpRedirector
{
    private const int ErrorAccessDenied = 5;
    private const int ErrorServiceRequestTimeout = 1053;
    private const int ErrorServiceDatabaseLocked = 1055;
    private const int ErrorServiceDisabled = 1058;
    private const int ErrorServiceMarkedForDelete = 1072;

    private readonly RedirectorSettings _settings;
    private readonly HashSet<string> _selectedProcessNames;
    private readonly FlowMap _flowMap = new();
    private readonly Func<FlowTuple, ProcessOwner?> _findOwner;

    public TcpRedirector(RedirectorSettings settings, Func<FlowTuple, ProcessOwner?>? findOwner = null)
    {
        _settings = settings;
        _selectedProcessNames = settings.SelectedProcessNames.Where(ProcessNameRules.IsSelectable)
            .ToHashSet(StringComparer.OrdinalIgnoreCase);
        _findOwner = findOwner ?? new TcpOwnerResolver(settings.Log).FindOwner;
    }

    public async Task RunAsync(CancellationToken cancellationToken, EventWaitHandle? ready = null)
    {
        using var stop = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
        using var divertStop = new CancellationTokenSource();
        Task divertTask = Task.CompletedTask;
        try
        {
            using var relay = new TransparentTcpRelay(_settings, _flowMap);
            var relayTask = relay.RunAsync(stop.Token);
            divertTask = Task.Run(() => DivertLoop(divertStop.Token, stop.Token, ready), divertStop.Token);
            await Task.WhenAny(relayTask, divertTask).ConfigureAwait(false);
            // Translate the reflected sockets' last FIN/RST before closing the driver.
            stop.Cancel();
            await relayTask.ConfigureAwait(false);
        }
        finally
        {
            divertStop.Cancel();
            await divertTask.ConfigureAwait(false);
        }
    }

    // WinDivert sees both directions of a loopback flow as outbound.
    internal static string CaptureFilter(ushort port) =>
        FormattableString.Invariant($"outbound and ip and tcp and (!loopback or (loopback and ip.SrcAddr == 127.0.0.1 and ip.DstAddr == 127.0.0.2 and tcp.SrcPort == {port}))");

    private void DivertLoop(CancellationToken cancellationToken, CancellationToken relayStop, EventWaitHandle? ready)
    {
        var filter = CaptureFilter(_settings.ReflectionPort);
        _settings.Log.Info($"opening WinDivert with filter: {filter}");
        var handle = OpenWinDivertWithRetry(filter, cancellationToken);

        try
        {
            // Unblock a pending recv on tray shutdown. Close only after the
            // worker leaves the loop and the cancellation callback completes.
            using var shutdown = cancellationToken.Register(() =>
                WinDivertNative.WinDivertShutdown(handle, WinDivertNative.ShutdownRecv));
            _settings.Log.Info($"WinDivert opened with filter: {filter}");
            var packet = new byte[WinDivertNative.MtuMax];
            var lastSweep = Environment.TickCount64;
            if (!relayStop.IsCancellationRequested) ready?.Set();
            // ShutdownRecv leaves queued packets available to reinject.
            while (true)
            {
                var address = new WinDivertAddress();
                if (!WinDivertNative.WinDivertRecv(handle, packet, (uint)packet.Length, out var length, ref address))
                {
                    var error = WinDivertNative.LastError();
                    if (cancellationToken.IsCancellationRequested)
                    {
                        return;
                    }

                    throw error;
                }

                if (Ipv4TcpPacket.TryParse(packet, length, out var tcp) && tcp is not null)
                {
                    var action = Rewrite(tcp, ref address, relayStop.IsCancellationRequested);
                    if (action == PacketAction.Drop)
                    {
                        continue;
                    }

                    if (action == PacketAction.Reflect &&
                        !WinDivertNative.WinDivertHelperCalcChecksums(packet, tcp.Length, ref address, 0))
                    {
                        var error = WinDivertNative.LastError();
                        _settings.Log.Warn($"checksum calculation failed: {error.Message} ({error.NativeErrorCode})");
                        continue;
                    }
                }

                if (!WinDivertNative.WinDivertSend(handle, packet, length, out _, ref address))
                {
                    var error = WinDivertNative.LastError();
                    _settings.Log.Warn($"WinDivertSend failed: {error.Message} ({error.NativeErrorCode})");
                }

                if (Environment.TickCount64 - lastSweep > 60_000)
                {
                    _flowMap.Sweep(TimeSpan.FromMinutes(2));
                    lastSweep = Environment.TickCount64;
                }
            }
        }
        finally
        {
            WinDivertNative.WinDivertClose(handle);
        }
    }

    internal PacketAction Rewrite(Ipv4TcpPacket packet, ref WinDivertAddress address, bool stopping = false)
    {
        if (!address.Outbound || address.IPv6)
        {
            return PacketAction.Pass;
        }

        var tuple = packet.Tuple;
        if (tuple.SourcePort == 0 || tuple.DestinationPort == 0)
        {
            return PacketAction.Pass;
        }

        if (tuple.SourceAddress == AcceptedKey.Listener && tuple.SourcePort == _settings.ReflectionPort)
        {
            var key = new AcceptedKey(tuple.SourceAddress, tuple.DestinationAddress, tuple.DestinationPort);
            if (!_flowMap.TryGetPeer(key, out var reply))
            {
                return PacketAction.Pass;
            }

            if (reply.Retired.IsCancellationRequested)
            {
                return PacketAction.Drop;
            }

            packet.SourceAddress = reply.RemoteAddress;
            packet.DestinationAddress = reply.ClientAddress;
            packet.SourcePort = reply.RemotePort;
            packet.DestinationPort = reply.ClientPort;
            address.IfIdx = reply.IfIdx;
            address.SubIfIdx = reply.SubIfIdx;
            address.Outbound = false;
            return PacketAction.Reflect;
        }

        FlowMapping? mapping;
        if (packet.IsSyn && !packet.IsAck)
        {
            if (ShouldBypassDestination(tuple.DestinationAddress, tuple.DestinationPort))
            {
                return PacketAction.Pass;
            }

            // A fresh SYN can reuse another process's exact four-tuple.
            var owner = stopping ? null : _findOwner(tuple);
            if (owner is null || owner.ProcessId <= 4 || owner.ProcessId == Environment.ProcessId ||
                !_selectedProcessNames.Contains(owner.ProcessName))
            {
                _flowMap.Retire(tuple);
                return PacketAction.Pass;
            }

            mapping = _flowMap.Open(tuple, owner, packet.SequenceNumber, address.IfIdx, address.SubIfIdx);
            if (mapping is null)
            {
                _settings.Log.Warn($"no reflection port available for {tuple}");
                return PacketAction.Drop;
            }

            _settings.Log.Info($"proxy flow PID={owner.ProcessId} {owner.ProcessName} {tuple}");
        }
        else if (!_flowMap.TryGetOriginal(tuple, out mapping))
        {
            return PacketAction.Pass;
        }

        packet.SourceAddress = AcceptedKey.Peer;
        packet.DestinationAddress = AcceptedKey.Listener;
        packet.SourcePort = mapping.PeerPort;
        packet.DestinationPort = _settings.ReflectionPort;
        address.Outbound = true;
        return PacketAction.Reflect;
    }

    private bool ShouldBypassDestination(uint destinationAddress, ushort destinationPort)
    {
        if (_settings.Proxy.Port == destinationPort &&
            IPAddress.TryParse(_settings.Proxy.Host, out var proxyAddress) &&
            proxyAddress.AddressFamily == AddressFamily.InterNetwork &&
            Ipv4TcpPacket.AddressToUInt32(proxyAddress) == destinationAddress)
        {
            return true;
        }

        var first = destinationAddress >> 24;
        var second = (destinationAddress >> 16) & 255;
        return first is 0 or 10 or 127 or >= 224 ||
            (first == 169 && second == 254) ||
            (first == 172 && second is >= 16 and <= 31) ||
            (first == 192 && second == 168);
    }

    private IntPtr OpenWinDivertWithRetry(string filter, CancellationToken cancellationToken)
    {
        var handle = WinDivertNative.InvalidHandleValue;
        Win32Exception? lastError = null;

        for (var attempt = 1; attempt <= 8; attempt++)
        {
            handle = WinDivertNative.WinDivertOpen(filter, WinDivertNative.LayerNetwork, 123, 0);
            if (handle != WinDivertNative.InvalidHandleValue)
            {
                return handle;
            }

            lastError = WinDivertNative.LastError();
            if (!ShouldRetryWinDivertOpen(lastError.NativeErrorCode) || attempt == 8)
            {
                throw lastError;
            }

            _settings.Log.Warn($"WinDivertOpen failed, retrying: {lastError.Message} ({lastError.NativeErrorCode})");
            if (cancellationToken.WaitHandle.WaitOne(TimeSpan.FromMilliseconds(750)))
            {
                throw new OperationCanceledException(cancellationToken);
            }
        }

        throw lastError ?? new Win32Exception(ErrorAccessDenied);
    }

    private static bool ShouldRetryWinDivertOpen(int errorCode)
    {
        return errorCode is ErrorServiceDisabled
            or ErrorServiceMarkedForDelete
            or ErrorServiceRequestTimeout
            or ErrorServiceDatabaseLocked;
    }
}
