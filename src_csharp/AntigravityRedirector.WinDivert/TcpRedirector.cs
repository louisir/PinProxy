using System.ComponentModel;
using System.Net;
using AntigravityRedirector.Core;

namespace AntigravityRedirector.WinDivert;

internal sealed class TcpRedirector : IDisposable
{
    private const int ErrorAccessDenied = 5;
    private const int ErrorServiceRequestTimeout = 1053;
    private const int ErrorServiceDatabaseLocked = 1055;
    private const int ErrorServiceDisabled = 1058;
    private const int ErrorServiceMarkedForDelete = 1072;

    private readonly RedirectorSettings _settings;
    private readonly HashSet<string> _selectedProcessNames;
    private readonly HashSet<string> _directProcessNames;
    private readonly object _handleLock = new();
    private readonly FlowMap _flowMap = new();
    private readonly TcpOwnerResolver _ownerResolver;
    private IntPtr _handle = IntPtr.Zero;

    public TcpRedirector(RedirectorSettings settings)
    {
        _settings = settings;
        _selectedProcessNames = settings.SelectedProcessNames.ToHashSet(StringComparer.OrdinalIgnoreCase);
        _directProcessNames = ProcessNameRules.SplitProcessNames(ProcessNameRules.DirectProxyProcesses)
            .ToHashSet(StringComparer.OrdinalIgnoreCase);
        _ownerResolver = new TcpOwnerResolver(settings.Log);
    }

    public async Task RunAsync(CancellationToken cancellationToken)
    {
        using var linkedCts = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
        using var relay = new TransparentTcpRelay(_settings, _flowMap);
        var relayTask = relay.RunAsync(linkedCts.Token);
        var divertTask = Task.Run(() => DivertLoop(linkedCts.Token), linkedCts.Token);

        var completed = await Task.WhenAny(relayTask, divertTask).ConfigureAwait(false);
        if (completed.IsFaulted)
        {
            linkedCts.Cancel();
            try
            {
                await Task.WhenAll(relayTask, divertTask).ConfigureAwait(false);
            }
            catch
            {
                // The completed task is awaited below so the original failure is preserved.
            }

            await completed.ConfigureAwait(false);
        }

        if (completed.IsCanceled)
        {
            linkedCts.Cancel();
            await completed.ConfigureAwait(false);
        }

        linkedCts.Cancel();
        await Task.WhenAll(relayTask, divertTask).ConfigureAwait(false);
    }

    private void DivertLoop(CancellationToken cancellationToken)
    {
        var filter = "outbound and ip and tcp";
        _settings.Log.Info($"opening WinDivert with filter: {filter}");
        var handle = OpenWinDivertWithRetry(filter, cancellationToken);
        if (handle == WinDivertNative.InvalidHandleValue)
        {
            throw WinDivertNative.LastError();
        }

        SetHandle(handle);
        using var closeOnCancel = cancellationToken.Register(CloseHandle);

        _settings.Log.Info($"WinDivert opened with filter: {filter}");
        var packet = new byte[WinDivertNative.MtuMax];
        var lastSweep = DateTimeOffset.UtcNow;

        try
        {
            while (!cancellationToken.IsCancellationRequested)
            {
                handle = GetHandle();
                if (handle == IntPtr.Zero || handle == WinDivertNative.InvalidHandleValue)
                {
                    return;
                }

                var address = new WinDivertAddress();
                if (!WinDivertNative.WinDivertRecv(handle, packet, (uint)packet.Length, out var packetLength, ref address))
                {
                    var error = WinDivertNative.LastError();
                    if (cancellationToken.IsCancellationRequested)
                    {
                        return;
                    }

                    _settings.Log.Warn($"WinDivertRecv failed: {error.Message} ({error.NativeErrorCode})");
                    continue;
                }

                if (!Ipv4TcpPacket.TryParse(packet, packetLength, out var tcpPacket) || tcpPacket is null)
                {
                    Send(packet, packetLength, ref address);
                    continue;
                }

                var modified = TryRewrite(tcpPacket, ref address);
                if (modified)
                {
                    if (!WinDivertNative.WinDivertHelperCalcChecksums(packet, tcpPacket.Length, ref address, 0))
                    {
                        var error = WinDivertNative.LastError();
                        _settings.Log.Warn($"checksum calculation failed: {error.Message} ({error.NativeErrorCode})");
                    }
                }

                Send(packet, tcpPacket.Length, ref address);

                if (DateTimeOffset.UtcNow - lastSweep > TimeSpan.FromMinutes(1))
                {
                    _flowMap.Sweep(TimeSpan.FromMinutes(10));
                    lastSweep = DateTimeOffset.UtcNow;
                }
            }
        }
        finally
        {
            CloseHandle();
        }
    }

    private bool TryRewrite(Ipv4TcpPacket packet, ref WinDivertAddress address)
    {
        if (!address.Outbound || address.IPv6)
        {
            return false;
        }

        var tuple = packet.Tuple;
        if (tuple.SourcePort == _settings.ReflectionPort &&
            _flowMap.TryGetAcceptedPeer(tuple.DestinationAddress, tuple.DestinationPort, out var proxyMapping))
        {
            RewriteProxyToClient(packet, proxyMapping, ref address);
            return true;
        }

        if (_flowMap.TryGetOriginal(tuple, out var existing))
        {
            RewriteClientToProxy(packet, existing, ref address);
            return true;
        }

        if (!packet.IsSyn || packet.IsAck)
        {
            return false;
        }

        if (ShouldBypassDestination(tuple.DestinationAddress, tuple.DestinationPort))
        {
            return false;
        }

        var owner = _ownerResolver.FindOwner(tuple);
        if (owner is null)
        {
            _settings.Log.Warn($"no owning process found for SYN {tuple}; allowing direct");
            return false;
        }

        if (_directProcessNames.Contains(owner.ProcessName))
        {
            return false;
        }

        if (!_selectedProcessNames.Contains(owner.ProcessName))
        {
            return false;
        }

        var mapping = _flowMap.AddOrUpdate(tuple, owner);
        _settings.Log.Info($"proxy flow PID={owner.ProcessId} {owner.ProcessName} {tuple}");
        RewriteClientToProxy(packet, mapping, ref address);
        return true;
    }

    private void RewriteClientToProxy(Ipv4TcpPacket packet, FlowMapping mapping, ref WinDivertAddress address)
    {
        packet.SourceAddress = mapping.RemoteAddress;
        packet.DestinationAddress = mapping.ClientAddress;
        packet.DestinationPort = _settings.ReflectionPort;
        address.Outbound = false;
    }

    private static void RewriteProxyToClient(Ipv4TcpPacket packet, FlowMapping mapping, ref WinDivertAddress address)
    {
        packet.SourceAddress = mapping.RemoteAddress;
        packet.DestinationAddress = mapping.ClientAddress;
        packet.SourcePort = mapping.RemotePort;
        address.Outbound = false;
    }

    private bool ShouldBypassDestination(uint destinationAddress, ushort destinationPort)
    {
        if (destinationPort == _settings.ReflectionPort)
        {
            return true;
        }

        if (_settings.Proxy.Port == destinationPort &&
            IPAddress.TryParse(_settings.Proxy.Host, out var proxyAddress) &&
            Ipv4TcpPacket.AddressToUInt32(proxyAddress) == destinationAddress)
        {
            return true;
        }

        Span<byte> bytes = stackalloc byte[4];
        System.Buffers.Binary.BinaryPrimitives.WriteUInt32BigEndian(bytes, destinationAddress);
        var first = bytes[0];
        var second = bytes[1];

        if (first == 0 || first == 10 || first == 127 || first >= 224)
        {
            return true;
        }

        if (first == 169 && second == 254)
        {
            return true;
        }

        if (first == 172 && second is >= 16 and <= 31)
        {
            return true;
        }

        if (first == 192 && second == 168)
        {
            return true;
        }

        return false;
    }

    private void Send(byte[] packet, uint packetLength, ref WinDivertAddress address)
    {
        var handle = GetHandle();
        if (handle == IntPtr.Zero || handle == WinDivertNative.InvalidHandleValue)
        {
            return;
        }

        if (!WinDivertNative.WinDivertSend(handle, packet, packetLength, out _, ref address))
        {
            var error = WinDivertNative.LastError();
            _settings.Log.Warn($"WinDivertSend failed: {error.Message} ({error.NativeErrorCode})");
        }
    }

    private void SetHandle(IntPtr handle)
    {
        lock (_handleLock)
        {
            _handle = handle;
        }
    }

    private IntPtr GetHandle()
    {
        lock (_handleLock)
        {
            return _handle;
        }
    }

    private void CloseHandle()
    {
        IntPtr handle;
        lock (_handleLock)
        {
            handle = _handle;
            _handle = IntPtr.Zero;
        }

        if (handle != IntPtr.Zero && handle != WinDivertNative.InvalidHandleValue)
        {
            WinDivertNative.WinDivertClose(handle);
        }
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

    public void Dispose()
    {
        CloseHandle();
    }
}
