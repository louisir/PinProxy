using System.Buffers.Binary;
using System.ComponentModel;
using System.Diagnostics;
using System.Net;
using System.Runtime.InteropServices;

namespace AntigravityRedirector.WinDivert;

internal sealed class TcpOwnerResolver
{
    private const int AfInet = 2;
    private const int TcpTableOwnerPidAll = 5;
    private readonly BackendLog _log;

    public TcpOwnerResolver(BackendLog log)
    {
        _log = log;
    }

    public ProcessOwner? FindOwner(FlowTuple tuple)
    {
        var rows = GetRows();
        foreach (var row in rows)
        {
            if (row.LocalAddress == tuple.SourceAddress &&
                row.LocalPort == tuple.SourcePort &&
                row.RemoteAddress == tuple.DestinationAddress &&
                row.RemotePort == tuple.DestinationPort)
            {
                return BuildOwner(row.ProcessId);
            }
        }

        return null;
    }

    private ProcessOwner? BuildOwner(int processId)
    {
        try
        {
            using var process = Process.GetProcessById(processId);
            var name = process.ProcessName.EndsWith(".exe", StringComparison.OrdinalIgnoreCase)
                ? process.ProcessName
                : process.ProcessName + ".exe";
            return new ProcessOwner(processId, name);
        }
        catch (Exception ex) when (ex is ArgumentException or InvalidOperationException or Win32Exception)
        {
            _log.Warn($"failed to resolve process name for PID {processId}: {ex.Message}");
            return new ProcessOwner(processId, $"pid:{processId}");
        }
    }

    private static IReadOnlyList<TcpTableRow> GetRows()
    {
        var size = 0;
        var result = GetExtendedTcpTable(IntPtr.Zero, ref size, false, AfInet, TcpTableOwnerPidAll, 0);
        if (result != 0 && result != 122)
        {
            throw new Win32Exception(result);
        }

        var buffer = Marshal.AllocHGlobal(size);
        try
        {
            result = GetExtendedTcpTable(buffer, ref size, false, AfInet, TcpTableOwnerPidAll, 0);
            if (result != 0)
            {
                throw new Win32Exception(result);
            }

            var rowCount = Marshal.ReadInt32(buffer);
            var rows = new List<TcpTableRow>(rowCount);
            var rowPtr = IntPtr.Add(buffer, sizeof(uint));
            var rowSize = Marshal.SizeOf<MibTcpRowOwnerPid>();

            for (var i = 0; i < rowCount; i++)
            {
                var row = Marshal.PtrToStructure<MibTcpRowOwnerPid>(rowPtr);
                rows.Add(TcpTableRow.FromNative(row));
                rowPtr = IntPtr.Add(rowPtr, rowSize);
            }

            return rows;
        }
        finally
        {
            Marshal.FreeHGlobal(buffer);
        }
    }

    [DllImport("iphlpapi.dll", SetLastError = true)]
    private static extern int GetExtendedTcpTable(
        IntPtr tcpTable,
        ref int tcpTableLength,
        bool sort,
        int ipVersion,
        int tableClass,
        uint reserved);

    [StructLayout(LayoutKind.Sequential)]
    private struct MibTcpRowOwnerPid
    {
        public uint State;
        public uint LocalAddress;
        public uint LocalPort;
        public uint RemoteAddress;
        public uint RemotePort;
        public uint OwningPid;
    }

    private readonly record struct TcpTableRow(uint LocalAddress, ushort LocalPort, uint RemoteAddress, ushort RemotePort, int ProcessId)
    {
        public static TcpTableRow FromNative(MibTcpRowOwnerPid row)
        {
            return new TcpTableRow(
                NativeAddressToBigEndian(row.LocalAddress),
                NativePortToUInt16(row.LocalPort),
                NativeAddressToBigEndian(row.RemoteAddress),
                NativePortToUInt16(row.RemotePort),
                checked((int)row.OwningPid));
        }

        private static uint NativeAddressToBigEndian(uint value)
        {
            Span<byte> nativeBytes = stackalloc byte[4];
            BitConverter.TryWriteBytes(nativeBytes, value);
            return BinaryPrimitives.ReadUInt32BigEndian(nativeBytes);
        }

        private static ushort NativePortToUInt16(uint value)
        {
            Span<byte> nativeBytes = stackalloc byte[4];
            BitConverter.TryWriteBytes(nativeBytes, value);
            return BinaryPrimitives.ReadUInt16BigEndian(nativeBytes);
        }
    }
}

internal sealed record ProcessOwner(int ProcessId, string ProcessName);
