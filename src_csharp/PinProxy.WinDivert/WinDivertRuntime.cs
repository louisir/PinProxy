using System.Runtime.InteropServices;

namespace PinProxy.WinDivert;

internal static class WinDivertRuntime
{
    public static void Configure(string? directory, BackendLog log)
    {
        if (string.IsNullOrWhiteSpace(directory))
        {
            return;
        }

        var fullPath = Path.GetFullPath(directory);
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

        // Resolve only the configured binary, without changing the process-wide
        // DLL search path or loading the driver library during a dry run.
        var library = new Lazy<IntPtr>(() => NativeLibrary.Load(dllPath));
        NativeLibrary.SetDllImportResolver(typeof(WinDivertNative).Assembly, (name, _, _) =>
            name.Equals("WinDivert.dll", StringComparison.OrdinalIgnoreCase) ? library.Value : IntPtr.Zero);

        log.Info($"WinDivert runtime directory={fullPath}");
    }
}
