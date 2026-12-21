using System.Buffers.Binary;
using System.Net;

namespace PinProxy.WinDivert;

internal readonly record struct FlowTuple(uint SourceAddress, ushort SourcePort, uint DestinationAddress, ushort DestinationPort)
{
    public FlowTuple Reverse() => new(DestinationAddress, DestinationPort, SourceAddress, SourcePort);

    public override string ToString()
    {
        return $"{AddressText(SourceAddress)}:{SourcePort}->{AddressText(DestinationAddress)}:{DestinationPort}";
    }

    public static string AddressText(uint address)
    {
        Span<byte> bytes = stackalloc byte[4];
        BinaryPrimitives.WriteUInt32BigEndian(bytes, address);
        return new IPAddress(bytes).ToString();
    }
}

internal sealed class Ipv4TcpPacket
{
    private readonly byte[] _packet;
    private readonly int _tcpOffset;

    private Ipv4TcpPacket(byte[] packet, uint length, int tcpOffset)
    {
        _packet = packet;
        Length = length;
        _tcpOffset = tcpOffset;
    }

    public uint Length { get; }

    public uint SourceAddress
    {
        get => BinaryPrimitives.ReadUInt32BigEndian(_packet.AsSpan(12, 4));
        set => BinaryPrimitives.WriteUInt32BigEndian(_packet.AsSpan(12, 4), value);
    }

    public uint DestinationAddress
    {
        get => BinaryPrimitives.ReadUInt32BigEndian(_packet.AsSpan(16, 4));
        set => BinaryPrimitives.WriteUInt32BigEndian(_packet.AsSpan(16, 4), value);
    }

    public ushort SourcePort
    {
        get => BinaryPrimitives.ReadUInt16BigEndian(_packet.AsSpan(_tcpOffset, 2));
        set => BinaryPrimitives.WriteUInt16BigEndian(_packet.AsSpan(_tcpOffset, 2), value);
    }

    public ushort DestinationPort
    {
        get => BinaryPrimitives.ReadUInt16BigEndian(_packet.AsSpan(_tcpOffset + 2, 2));
        set => BinaryPrimitives.WriteUInt16BigEndian(_packet.AsSpan(_tcpOffset + 2, 2), value);
    }

    public bool IsSyn => (_packet[_tcpOffset + 13] & 0x02) != 0;

    public bool IsAck => (_packet[_tcpOffset + 13] & 0x10) != 0;

    public uint SequenceNumber => BinaryPrimitives.ReadUInt32BigEndian(_packet.AsSpan(_tcpOffset + 4, 4));

    public FlowTuple Tuple => new(SourceAddress, SourcePort, DestinationAddress, DestinationPort);

    public static bool TryParse(byte[] packet, uint length, out Ipv4TcpPacket? parsed)
    {
        parsed = null;
        if (length < 40 || length > packet.Length)
        {
            return false;
        }

        var span = packet.AsSpan(0, checked((int)length));
        var version = span[0] >> 4;
        var headerLength = (span[0] & 0x0F) * 4;
        if (version != 4 || headerLength < 20 || span.Length < headerLength + 20)
        {
            return false;
        }

        if (span[9] != 6)
        {
            return false;
        }

        var frag = BinaryPrimitives.ReadUInt16BigEndian(span.Slice(6, 2));
        var fragmentOffset = frag & 0x1FFF;
        var moreFragments = (frag & 0x2000) != 0;
        if (fragmentOffset != 0 || moreFragments)
        {
            return false;
        }

        var totalLength = BinaryPrimitives.ReadUInt16BigEndian(span.Slice(2, 2));
        var tcpHeaderLength = (span[headerLength + 12] >> 4) * 4;
        if (totalLength > span.Length || tcpHeaderLength < 20 || totalLength < headerLength + tcpHeaderLength)
        {
            return false;
        }

        parsed = new Ipv4TcpPacket(packet, (uint)totalLength, headerLength);
        return true;
    }

    public static uint AddressToUInt32(IPAddress address)
    {
        var bytes = address.GetAddressBytes();
        if (bytes.Length != 4)
        {
            throw new ArgumentException("Only IPv4 addresses are supported.", nameof(address));
        }

        return BinaryPrimitives.ReadUInt32BigEndian(bytes);
    }
}
