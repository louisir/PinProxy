using System.Buffers.Binary;
using System.Net;
using System.Net.Sockets;
using AntigravityRedirector.Core;

namespace AntigravityRedirector.WinDivert;

internal sealed class TransparentTcpRelay : IDisposable
{
    private readonly RedirectorSettings _settings;
    private readonly FlowMap _flowMap;
    private readonly TcpListener _listener;

    public TransparentTcpRelay(RedirectorSettings settings, FlowMap flowMap)
    {
        _settings = settings;
        _flowMap = flowMap;
        _listener = new TcpListener(IPAddress.Any, settings.ReflectionPort);
    }

    public async Task RunAsync(CancellationToken cancellationToken)
    {
        _listener.Start(128);
        _settings.Log.Info($"local reflection listener started on 0.0.0.0:{_settings.ReflectionPort}");

        while (!cancellationToken.IsCancellationRequested)
        {
            TcpClient client;
            try
            {
                client = await _listener.AcceptTcpClientAsync(cancellationToken).ConfigureAwait(false);
            }
            catch (OperationCanceledException)
            {
                return;
            }

            _ = Task.Run(() => HandleClientAsync(client, cancellationToken), cancellationToken);
        }
    }

    private async Task HandleClientAsync(TcpClient client, CancellationToken cancellationToken)
    {
        using var clientDisposer = client;
        if (client.Client.RemoteEndPoint is not IPEndPoint remoteEndPoint ||
            remoteEndPoint.Address.AddressFamily != AddressFamily.InterNetwork)
        {
            _settings.Log.Warn("accepted non-IPv4 reflected connection; closing");
            return;
        }

        var remoteAddress = Ipv4TcpPacket.AddressToUInt32(remoteEndPoint.Address);
        var remotePort = checked((ushort)remoteEndPoint.Port);
        var mapping = await WaitForMappingAsync(remoteAddress, remotePort, cancellationToken).ConfigureAwait(false);
        if (mapping is null)
        {
            _settings.Log.Warn($"no mapping for reflected peer {remoteEndPoint}; closing");
            return;
        }

        using var upstream = new TcpClient();
        try
        {
            await UpstreamProxyConnector.ConnectAsync(upstream, _settings.Proxy, mapping, cancellationToken).ConfigureAwait(false);
            _settings.Log.Info($"relay connected {mapping.Owner.ProcessName} {mapping.OriginalTuple} via {_settings.Proxy}");

            await RelayBothWaysAsync(client, upstream, cancellationToken).ConfigureAwait(false);
        }
        catch (Exception ex) when (ex is IOException or SocketException or InvalidOperationException)
        {
            _settings.Log.Warn($"relay failed for {mapping.OriginalTuple}: {ex.Message}");
        }
    }

    private async Task<FlowMapping?> WaitForMappingAsync(uint remoteAddress, ushort remotePort, CancellationToken cancellationToken)
    {
        for (var i = 0; i < 40; i++)
        {
            if (_flowMap.TryGetAcceptedPeer(remoteAddress, remotePort, out var mapping))
            {
                return mapping;
            }

            await Task.Delay(25, cancellationToken).ConfigureAwait(false);
        }

        return null;
    }

    private static async Task RelayBothWaysAsync(TcpClient client, TcpClient upstream, CancellationToken cancellationToken)
    {
        using var clientStream = client.GetStream();
        using var upstreamStream = upstream.GetStream();

        var clientToUpstream = CopyAndShutdownAsync(clientStream, upstreamStream, upstream, cancellationToken);
        var upstreamToClient = CopyAndShutdownAsync(upstreamStream, clientStream, client, cancellationToken);
        await Task.WhenAny(clientToUpstream, upstreamToClient).ConfigureAwait(false);
    }

    private static async Task CopyAndShutdownAsync(
        NetworkStream source,
        NetworkStream destination,
        TcpClient destinationClient,
        CancellationToken cancellationToken)
    {
        try
        {
            await source.CopyToAsync(destination, cancellationToken).ConfigureAwait(false);
        }
        catch (IOException)
        {
        }
        catch (SocketException)
        {
        }
        finally
        {
            try
            {
                destinationClient.Client.Shutdown(SocketShutdown.Send);
            }
            catch (SocketException)
            {
            }
            catch (ObjectDisposedException)
            {
            }
        }
    }

    public void Dispose()
    {
        _listener.Stop();
    }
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

    private static async Task ConnectSocks5Async(NetworkStream stream, FlowMapping mapping, CancellationToken cancellationToken)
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
        if (header[0] != 0x05 || header[1] != 0x00)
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

        await ReadExactAsync(stream, addressLength + 2, cancellationToken).ConfigureAwait(false);
    }

    private static async Task ConnectHttpAsync(NetworkStream stream, FlowMapping mapping, CancellationToken cancellationToken)
    {
        var host = FlowTuple.AddressText(mapping.RemoteAddress);
        var request =
            $"CONNECT {host}:{mapping.RemotePort} HTTP/1.1\r\n" +
            $"Host: {host}:{mapping.RemotePort}\r\n" +
            "Proxy-Connection: keep-alive\r\n\r\n";

        var bytes = System.Text.Encoding.ASCII.GetBytes(request);
        await stream.WriteAsync(bytes, cancellationToken).ConfigureAwait(false);

        using var buffer = new MemoryStream();
        var temp = new byte[1];
        while (buffer.Length < 8192)
        {
            var read = await stream.ReadAsync(temp, cancellationToken).ConfigureAwait(false);
            if (read == 0)
            {
                throw new IOException("HTTP proxy closed connection during CONNECT.");
            }

            buffer.WriteByte(temp[0]);
            var data = buffer.ToArray();
            if (data.Length >= 4 &&
                data[^4] == '\r' &&
                data[^3] == '\n' &&
                data[^2] == '\r' &&
                data[^1] == '\n')
            {
                var header = System.Text.Encoding.ASCII.GetString(data);
                if (!header.StartsWith("HTTP/1.1 2", StringComparison.OrdinalIgnoreCase) &&
                    !header.StartsWith("HTTP/1.0 2", StringComparison.OrdinalIgnoreCase))
                {
                    throw new InvalidOperationException($"HTTP proxy CONNECT failed: {header.Split('\r', '\n')[0]}");
                }

                return;
            }
        }

        throw new IOException("HTTP proxy CONNECT response header is too large.");
    }

    private static async Task<byte[]> ReadExactAsync(NetworkStream stream, int length, CancellationToken cancellationToken)
    {
        var buffer = new byte[length];
        var offset = 0;
        while (offset < length)
        {
            var read = await stream.ReadAsync(buffer.AsMemory(offset, length - offset), cancellationToken).ConfigureAwait(false);
            if (read == 0)
            {
                throw new IOException("Proxy connection closed unexpectedly.");
            }

            offset += read;
        }

        return buffer;
    }
}
