using System.Text.Json;

namespace PinProxy.Tray;

internal static class Program
{
    [STAThread]
    private static void Main()
    {
        using var instance = new Mutex(false, @"Local\PinProxyTray", out var firstInstance);
        if (!firstInstance)
        {
            return;
        }

        ApplicationConfiguration.Initialize();
        try
        {
            using var context = new TrayApplicationContext();
            Application.Run(context);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or JsonException)
        {
            MessageBox.Show($"无法读取或保存配置。请检查 {Core.TrayConfigStore.UserConfigPath}\n{ex.Message}",
                "PinProxy", MessageBoxButtons.OK, MessageBoxIcon.Error);
        }
    }
}
