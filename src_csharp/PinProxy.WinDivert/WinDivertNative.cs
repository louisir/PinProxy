using System.ComponentModel;
using System.Runtime.InteropServices;

namespace PinProxy.WinDivert;

internal static partial class WinDivertNative
{
    public const int LayerNetwork = 0;
    public const int MtuMax = (40 + 0xFFFF);
    public static readonly IntPtr InvalidHandleValue = new(-1);

    [DllImport("WinDivert.dll", CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Ansi, SetLastError = true)]
    public static extern IntPtr WinDivertOpen(string filter, int layer, short priority, ulong flags);

    [DllImport("WinDivert.dll", CallingConvention = CallingConvention.Cdecl, SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static extern bool WinDivertRecv(
        IntPtr handle,
        byte[] packet,
        uint packetLen,
        out uint recvLen,
        ref WinDivertAddress address);

    [DllImport("WinDivert.dll", CallingConvention = CallingConvention.Cdecl, SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static extern bool WinDivertSend(
        IntPtr handle,
        byte[] packet,
        uint packetLen,
        out uint sendLen,
        ref WinDivertAddress address);

    [DllImport("WinDivert.dll", CallingConvention = CallingConvention.Cdecl, SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static extern bool WinDivertClose(IntPtr handle);

    public const int ShutdownRecv = 1;

    [DllImport("WinDivert.dll", CallingConvention = CallingConvention.Cdecl, SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static extern bool WinDivertShutdown(IntPtr handle, int how);

    [DllImport("WinDivert.dll", CallingConvention = CallingConvention.Cdecl, SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static extern bool WinDivertHelperCalcChecksums(
        byte[] packet,
        uint packetLen,
        ref WinDivertAddress address,
        ulong flags);

    public static Win32Exception LastError() => new(Marshal.GetLastWin32Error());
}

[StructLayout(LayoutKind.Sequential, Size = 80)]
internal struct WinDivertAddress
{
    public long Timestamp;
    private uint _flags;
    public uint Reserved2;
    public uint IfIdx;
    public uint SubIfIdx;

    public bool Outbound
    {
        readonly get => (_flags & (1u << 17)) != 0;
        set
        {
            if (value)
            {
                _flags |= 1u << 17;
            }
            else
            {
                _flags &= ~(1u << 17);
            }
        }
    }

    public readonly bool IPv6 => (_flags & (1u << 20)) != 0;
}
