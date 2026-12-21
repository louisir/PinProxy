using System.Buffers.Binary;
using System.Net;
using System.Net.Sockets;
using PinProxy.Core;

namespace PinProxy.WinDivert;

internal sealed class TransparentTcpRelay : IDisposable
{
    private readonly RedirectorSettings _settings;
    private readonly FlowMap _flowMap;
    private readonly TcpListener _listener;

    public TransparentTcpRelay(RedirectorSettings settings, FlowMap flowMap)
    {
        _settings = settings;
        _flowMap = flowMap;
        _listener = new TcpListener(IPAddress.Loopback, settings.ReflectionPort) { ExclusiveAddressUse = true };
        // Bind before opening WinDivert. A port conflict must not redirect any packets.
        _listener.Start(128);
    }

    public async Task RunAsync(CancellationToken cancellationToken)
    {
        _settings.Log.Info($"local reflection listener started on 127.0.0.1:{_settings.ReflectionPort}");
        using var stop = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
        var clients = new List<Task>();
        try
        {
            while (!stop.IsCancellationRequested)
            {
                var client = await _listener.AcceptTcpClientAsync(stop.Token).ConfigureAwait(false);
                clients.RemoveAll(task => task.IsCompleted);
                clients.Add(HandleClientAsync(client, stop.Token));
            }
        }
        catch (OperationCanceledException) when (stop.IsCancellationRequested)
        {
        }
        finally
        {
            stop.Cancel();
            await Task.WhenAll(clients).ConfigureAwait(false);
        }
    }

    private async Task HandleClientAsync(TcpClient client, CancellationToken cancellationToken)
    {
        using var clientDisposer = client;
        FlowMapping? claimed = null;
        try
        {
            if (client.Client.LocalEndPoint is not IPEndPoint local || client.Client.RemoteEndPoint is not IPEndPoint peer)
            {
                return;
            }

            // A real reflected SYN is indexed before it is sent. Reject unknown
            // or already accepted peers without waiting for future mappings.
            var key = new AcceptedKey(Ipv4TcpPacket.AddressToUInt32(local.Address),
                Ipv4TcpPacket.AddressToUInt32(peer.Address), checked((ushort)peer.Port));
            if (!_flowMap.TryClaim(key, out var mapping))
            {
                return;
            }

            claimed = mapping;
            using var upstream = new TcpClient();
            using var stop = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken, mapping.Retired.Token);
            using (var handshake = CancellationTokenSource.CreateLinkedTokenSource(stop.Token))
            {
                handshake.CancelAfter(TimeSpan.FromSeconds(20));
                await UpstreamProxyConnector.ConnectAsync(upstream, _settings.Proxy, mapping, handshake.Token).ConfigureAwait(false);
            }

            _settings.Log.Info($"relay connected {mapping.Owner.ProcessName} {mapping.OriginalTuple} via {_settings.Proxy}");
            await RelayBothWaysAsync(client.GetStream(), upstream.GetStream(),
                () => client.Client.Shutdown(SocketShutdown.Send),
                () => upstream.Client.Shutdown(SocketShutdown.Send), stop.Token).ConfigureAwait(false);
        }
        catch (OperationCanceledException)
        {
            if (!cancellationToken.IsCancellationRequested && claimed is not null && !claimed.Retired.IsCancellationRequested)
            {
                _settings.Log.Warn($"upstream handshake timed out for {claimed.OriginalTuple}");
            }
        }
        catch (Exception ex) when (ex is IOException or SocketException or InvalidOperationException or ArgumentException)
        {
            _settings.Log.Warn($"relay failed for {claimed?.OriginalTuple}: {ex.Message}");
        }
        finally
        {
            if (claimed is not null)
            {
                _flowMap.Release(claimed);
            }
        }
    }

    internal static async Task RelayBothWaysAsync(Stream client, Stream upstream, Action finishClient,
        Action finishUpstream, CancellationToken cancellationToken)
    {
        using var stop = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
        async Task CopyAsync(Stream source, Stream target, Action finish)
        {
            try
            {
                await source.CopyToAsync(target, stop.Token).ConfigureAwait(false);
                // A normal half-close still allows a response in the other direction.
                finish();
            }
            catch
            {
                stop.Cancel();
                throw;
            }
        }

        await Task.WhenAll(CopyAsync(client, upstream, finishUpstream),
            CopyAsync(upstream, client, finishClient)).ConfigureAwait(false);
    }

    public void Dispose() => _listener.Stop();
}

internal static class UpstreamProxyConnector
{
    public static async Task ConnectAsync(
        TcpClient client,
        ProxyEndpoint proxy,
        FlowMapping mapping,
        CancellationToken cancellationToken)
    {
        await client.ConnectAsync(proxy.Host, proxy.Port, cancellationToken).ConfigureAwait(false);
        var stream = client.GetStream();

        if (proxy.IsSocks)
        {
            await ConnectSocks5Async(stream, mapping, cancellationToken).ConfigureAwait(false);
            return;
        }

        if (proxy.IsHttpLike)
        {
            await ConnectHttpAsync(stream, mapping, cancellationToken).ConfigureAwait(false);
            return;
        }

        throw new InvalidOperationException($"Unsupported proxy scheme: {proxy.Scheme}");
    }

    internal static async Task ConnectSocks5Async(Stream stream, FlowMapping mapping, CancellationToken cancellationToken)
    {
        await stream.WriteAsync(new byte[] { 0x05, 0x01, 0x00 }, cancellationToken).ConfigureAwait(false);
        var response = await ReadExactAsync(stream, 2, cancellationToken).ConfigureAwait(false);
        if (response[0] != 0x05 || response[1] != 0x00)
        {
            throw new InvalidOperationException("SOCKS5 proxy rejected no-auth negotiation.");
        }

        var request = new byte[10];
        request[0] = 0x05;
        request[1] = 0x01;
        request[2] = 0x00;
        request[3] = 0x01;
        BinaryPrimitives.WriteUInt32BigEndian(request.AsSpan(4, 4), mapping.RemoteAddress);
        BinaryPrimitives.WriteUInt16BigEndian(request.AsSpan(8, 2), mapping.RemotePort);
        await stream.WriteAsync(request, cancellationToken).ConfigureAwait(false);

        var header = await ReadExactAsync(stream, 4, cancellationToken).ConfigureAwait(false);
        if (header[0] != 0x05 || header[1] != 0x00 || header[2] != 0x00)
        {
            throw new InvalidOperationException($"SOCKS5 proxy connect failed with code 0x{header[1]:X2}.");
        }

        var addressLength = header[3] switch
        {
            0x01 => 4,
            0x03 => (await ReadExactAsync(stream, 1, cancellationToken).ConfigureAwait(false))[0],
            0x04 => 16,
            _ => throw new InvalidOperationException("SOCKS5 proxy returned invalid address type.")
        };
        if (addressLength == 0) throw new InvalidOperationException("SOCKS5 proxy returned an empty domain name.");

        await ReadExactAsync(stream, addressLength + 2, cancellationToken).ConfigureAwait(false);
    }

    internal static async Task ConnectHttpAsync(Stream stream, FlowMapping mapping, CancellationToken cancellationToken)
    {
        var host = FlowTuple.AddressText(mapping.RemoteAddress);
        var request =
            $"CONNECT {host}:{mapping.RemotePort} HTTP/1.1\r\n" +
            $"Host: {host}:{mapping.RemotePort}\r\n" +
            "Proxy-Connection: keep-alive\r\n\r\n";

        var bytes = System.Text.Encoding.ASCII.GetBytes(request);
        await stream.WriteAsync(bytes, cancellationToken).ConfigureAwait(false);

        // Read through the delimiter only. Bytes after it already belong to the tunnel.
        var data = new byte[8192];
        for (var i = 0; i < data.Length; i++)
        {
            var read = await stream.ReadAsync(data.AsMemory(i, 1), cancellationToken).ConfigureAwait(false);
            if (read == 0)
            {
                throw new IOException("HTTP proxy closed connection during CONNECT.");
            }

            if (i >= 3 && data.AsSpan(i - 3, 4).SequenceEqual("\r\n\r\n"u8))
            {
                var statusLine = System.Text.Encoding.ASCII.GetString(data, 0, Array.IndexOf(data, (byte)'\r'));
                var parts = statusLine.Split(' ', StringSplitOptions.RemoveEmptyEntries);
                if (parts.Length < 2 || parts[0] is not ("HTTP/1.1" or "HTTP/1.0") ||
                    parts[1].Length != 3 || parts[1][0] != '2' || !parts[1].All(char.IsAsciiDigit))
                {
                    throw new InvalidOperationException($"HTTP proxy CONNECT failed: {statusLine}");
                }

                return;
            }
        }

        throw new IOException("HTTP proxy CONNECT response header is too large.");
    }

    private static async Task<byte[]> ReadExactAsync(Stream stream, int length, CancellationToken cancellationToken)
    {
        var buffer = new byte[length];
        await stream.ReadExactlyAsync(buffer, cancellationToken).ConfigureAwait(false);
        return buffer;
    }
}
