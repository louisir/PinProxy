using System.Runtime.InteropServices;

namespace AntigravityRedirector.WinDivert;

internal static partial class WinDivertRuntime
{
    public static void Configure(string? directory, BackendLog log)
    {
        if (string.IsNullOrWhiteSpace(directory))
        {
            return;
        }

        var fullPath = Path.GetFullPath(Environment.ExpandEnvironmentVariables(directory));
        var dllPath = Path.Combine(fullPath, "WinDivert.dll");
        var driverPath = Path.Combine(fullPath, "WinDivert64.sys");

        if (!File.Exists(dllPath))
        {
            throw new FileNotFoundException("WinDivert.dll was not found in the configured runtime directory.", dllPath);
        }

        if (!File.Exists(driverPath))
        {
            throw new FileNotFoundException("WinDivert64.sys was not found in the configured runtime directory.", driverPath);
        }

        if (!SetDllDirectory(fullPath))
        {
            throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error(), "Failed to set WinDivert runtime directory.");
        }

        log.Info($"WinDivert runtime directory={fullPath}");
    }

    [LibraryImport("kernel32.dll", EntryPoint = "SetDllDirectoryW", SetLastError = true, StringMarshalling = StringMarshalling.Utf16)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static partial bool SetDllDirectory(string pathName);
}
