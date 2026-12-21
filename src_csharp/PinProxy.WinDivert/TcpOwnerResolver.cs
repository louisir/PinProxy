using System.Buffers.Binary;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.ComponentModel;

namespace PinProxy.WinDivert;

internal sealed class TcpOwnerResolver(BackendLog log)
{
    private const int AfInet = 2;
    private const int TcpTableOwnerPidAll = 5;
    private const int ErrorInsufficientBuffer = 122;
    private const int SynSent = 3;
    private const int Established = 5;

    // Only the packet loop queries this instance. Reuse its buffer across
    // SYNs instead of materializing every connection into a managed list.
    private byte[] _buffer = new byte[16 * 1024];

    public ProcessOwner? FindOwner(FlowTuple tuple)
    {
        for (var attempt = 0; attempt < 4; attempt++)
        {
            var size = _buffer.Length;
            var result = GetExtendedTcpTable(_buffer, ref size, false, AfInet, TcpTableOwnerPidAll, 0);
            if (result == ErrorInsufficientBuffer)
            {
                // Concurrent opens can grow the table between calls.
                _buffer = new byte[size + 4096];
                continue;
            }

            if (result != 0)
            {
                log.Warn($"TCP owner lookup failed: {new Win32Exception(result).Message} ({result})");
                return null;
            }

            var pid = FindProcessId(_buffer, tuple);
            if (pid <= 4 || pid == Environment.ProcessId)
            {
                return null;
            }

            try
            {
                using var process = Process.GetProcessById(pid);
                return new ProcessOwner(pid, process.ProcessName + ".exe");
            }
            catch (Exception ex) when (ex is ArgumentException or InvalidOperationException or Win32Exception)
            {
                log.Warn($"failed to resolve process name for PID {pid}: {ex.Message}");
                return null;
            }
        }

        log.Warn("TCP owner lookup failed: connection table changed during all retries");
        return null;
    }

    internal static int FindProcessId(ReadOnlySpan<byte> table, FlowTuple tuple)
    {
        // MIB_TCPTABLE_OWNER_PID contains a DWORD count and six DWORDs per
        // record. Address/port fields use network order, state/PID do not.
        const int rowSize = 24;
        var count = BinaryPrimitives.ReadUInt32LittleEndian(table);
        table = table[sizeof(uint)..];
        for (var i = 0; i < count && table.Length >= rowSize; i++, table = table[rowSize..])
        {
            if (BinaryPrimitives.ReadUInt32LittleEndian(table) is SynSent or Established &&
                BinaryPrimitives.ReadUInt16BigEndian(table[8..]) == tuple.SourcePort &&
                BinaryPrimitives.ReadUInt16BigEndian(table[16..]) == tuple.DestinationPort &&
                BinaryPrimitives.ReadUInt32BigEndian(table[4..]) == tuple.SourceAddress &&
                BinaryPrimitives.ReadUInt32BigEndian(table[12..]) == tuple.DestinationAddress)
            {
                return BinaryPrimitives.ReadInt32LittleEndian(table[20..]);
            }
        }

        return 0;
    }

    [DllImport("iphlpapi.dll")]
    private static extern int GetExtendedTcpTable(
        [Out] byte[] tcpTable,
        ref int tcpTableLength,
        bool sort,
        int ipVersion,
        int tableClass,
        uint reserved);
}

internal sealed record ProcessOwner(int ProcessId, string ProcessName);
