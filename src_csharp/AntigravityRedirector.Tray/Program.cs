namespace AntigravityRedirector.Tray;

internal static class Program
{
    [STAThread]
    private static void Main()
    {
        ApplicationConfiguration.Initialize();
        using var scrollFilter = new ToolStripScrollFilter();
        Application.AddMessageFilter(scrollFilter);
        try
        {
            Application.Run(new TrayApplicationContext());
        }
        finally
        {
            Application.RemoveMessageFilter(scrollFilter);
        }
    }
}
