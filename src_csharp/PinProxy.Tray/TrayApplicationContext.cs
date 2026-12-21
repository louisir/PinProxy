using System.ComponentModel;
using System.Diagnostics;
using System.Globalization;
using System.Security.Principal;
using PinProxy.Core;

namespace PinProxy.Tray;

internal sealed class TrayApplicationContext : ApplicationContext
{
    private readonly NotifyIcon _notifyIcon;
    private readonly Icon _appIcon;
    private readonly ContextMenuStrip _menu = new();
    private readonly ToolStripMenuItem _status = new() { Enabled = false };
    private readonly ToolStripMenuItem _toggle = new("启用代理");
    private readonly ToolStripMenuItem _restart = new("重启代理");
    private readonly ToolStripMenuItem _clear = new("清空代理进程选择");
    private readonly ToolStripMenuItem _proxy = new();
    private readonly ToolStripMenuItem _autoStart = new("启动托盘时自动启用代理");
    private readonly ToolStripMenuItem _port = new();
    private readonly System.Windows.Forms.Timer _monitor = new() { Interval = 1000 };
    private TrayConfig _config;
    private Process? _backend;
    private EventWaitHandle? _stopEvent;
    private EventWaitHandle? _readyEvent;
    private long _startTicks;
    private BackendJob? _job;
    private bool _disposed;

    public TrayApplicationContext()
    {
        _config = TrayConfigStore.Load();
        _appIcon = LoadApplicationIcon();

        _toggle.Click += (_, _) => ToggleBackend();
        _restart.Click += (_, _) =>
        {
            if (StopBackend()) StartBackend();
        };
        _clear.Click += (_, _) => SaveConfig(_config with { SelectedProcessNames = [] });
        _proxy.Click += (_, _) => SetProxyEndpoint();
        _port.Click += (_, _) => SetReflectionPort();
        _autoStart.Click += (_, _) => SaveConfig(
            _config with { AutoStartWinDivertBackend = !_config.AutoStartWinDivertBackend }, restart: false);
        _menu.Items.AddRange(new ToolStripItem[]
        {
            _status,
            new ToolStripSeparator(),
            new ToolStripMenuItem("选择代理进程…", null, (_, _) => SelectProcesses()),
            _clear,
            _toggle,
            _restart,
            new ToolStripSeparator(),
            _proxy,
            _port,
            _autoStart,
            new ToolStripSeparator(),
            new ToolStripMenuItem("打开后端日志", null, (_, _) => OpenLog()),
            new ToolStripMenuItem("打开配置目录", null, (_, _) => OpenPath(TrayConfigStore.UserDirectory)),
            new ToolStripMenuItem("退出", null, (_, _) =>
            {
                if (StopBackend()) ExitThread();
            })
        });
        _menu.Opening += (_, _) => UpdateMenu();
        _notifyIcon = new NotifyIcon
        {
            Icon = _appIcon,
            Text = "PinProxy",
            ContextMenuStrip = _menu,
            Visible = true
        };

        // Check exits on the UI thread so a previous process cannot dispose a replacement.
        _monitor.Tick += (_, _) => CheckBackend();
        if (_config.ShouldAutoStart())
        {
            StartBackend();
        }
    }

    private bool IsBackendAlive => _backend is { HasExited: false };

    private static Icon LoadApplicationIcon()
    {
        try
        {
            var icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath);
            if (icon is not null)
            {
                return icon;
            }
        }
        catch (Exception ex) when (ex is ArgumentException or IOException or UnauthorizedAccessException)
        {
            // ExtractAssociatedIcon does not support all executable paths.
        }

        return (Icon)SystemIcons.Application.Clone();
    }

    private void UpdateMenu()
    {
        var count = _config.SelectedProcessNames.Count;
        var running = IsBackendAlive;
        var status = !running ? "代理未启用" : _readyEvent is null ? "代理运行中" : "代理启动中";
        _status.Text = $"PinProxy · {status} · 已选 {count} 项";
        _toggle.Text = running && _readyEvent is not null ? "取消启动" : "启用代理";
        _toggle.Checked = running && _readyEvent is null;
        _toggle.Enabled = running || count > 0;
        _restart.Enabled = running && _readyEvent is null;
        _clear.Enabled = count > 0;
        _autoStart.Checked = _config.AutoStartWinDivertBackend;
        _proxy.Text = $"代理端点  {_config.Proxy}";
        _port.Text = $"本地反射端口  {_config.WinDivertReflectionPort}";
    }

    private void SelectProcesses()
    {
        using var dialog = new ProcessSelectionDialog(_config.SelectedProcessNames, _appIcon);
        if (dialog.ShowDialog() != DialogResult.OK)
        {
            return;
        }

        var names = dialog.SelectedNames;
        if (!_config.SelectedProcessNames.SequenceEqual(names, StringComparer.OrdinalIgnoreCase))
        {
            SaveConfig(_config with { SelectedProcessNames = names });
        }
    }

    private void SetProxyEndpoint()
    {
        var value = PromptDialog.Show("设置代理端点", "SOCKS5 / HTTP 代理", _config.Proxy);
        if (value is null)
        {
            return;
        }

        if (!ProxyEndpoint.TryParse(value, "socks5", out var endpoint, out var error) || endpoint is null)
        {
            ShowError(error ?? "代理端点无效。");
            return;
        }

        if (endpoint.ToString() != _config.Proxy)
        {
            SaveConfig(_config with { Proxy = endpoint.ToString() });
        }
    }

    private void SetReflectionPort()
    {
        var value = PromptDialog.Show("设置本地反射端口", "本地 TCP 反射端口",
            _config.WinDivertReflectionPort.ToString(CultureInfo.InvariantCulture));
        if (value is null)
        {
            return;
        }

        if (value.Length > 5 || !ushort.TryParse(value, NumberStyles.None, CultureInfo.InvariantCulture, out var port) || port == 0)
        {
            ShowError("端口必须是 1 到 65535 的数字。");
            return;
        }

        if (port != _config.WinDivertReflectionPort)
        {
            SaveConfig(_config with { WinDivertReflectionPort = port });
        }
    }

    private void SaveConfig(TrayConfig next, bool restart = true)
    {
        if ((next.Proxy != _config.Proxy || next.WinDivertReflectionPort != _config.WinDivertReflectionPort) &&
            ProxyEndpoint.TryParse(next.Proxy, "socks5", out var endpoint, out _) &&
            endpoint!.ConflictsWithReflectionPort(next.WinDivertReflectionPort))
        {
            ShowError("本地代理端口与反射端口冲突，请使用不同的端口。");
            return;
        }

        var resume = restart && IsBackendAlive;
        if (resume && !StopBackend())
        {
            return;
        }

        try
        {
            TrayConfigStore.Save(next);
            _config = next;
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            ShowError($"保存配置失败，继续使用原配置。\n{ex.Message}");
        }

        if (resume && _config.SelectedProcessNames.Count > 0)
        {
            StartBackend();
        }
    }

    private void ToggleBackend()
    {
        if (IsBackendAlive)
        {
            StopBackend();
        }
        else
        {
            StartBackend();
        }
    }

    private void StartBackend()
    {
        if (IsBackendAlive || _config.SelectedProcessNames.Count == 0)
        {
            return;
        }

        ReleaseBackend();
        using var identity = WindowsIdentity.GetCurrent();
        if (!new WindowsPrincipal(identity).IsInRole(WindowsBuiltInRole.Administrator))
        {
            ShowError("请以管理员身份启动 PinProxy。");
            return;
        }

        if (!ProxyEndpoint.TryParse(_config.Proxy, "socks5", out var endpoint, out var error) || endpoint is null)
        {
            ShowError(error ?? "代理端点无效。");
            return;
        }

        if (endpoint.ConflictsWithReflectionPort(_config.WinDivertReflectionPort))
        {
            ShowError("本地代理端口与反射端口冲突，请使用不同的端口。");
            return;
        }

        var directory = AppContext.BaseDirectory;
        foreach (var file in new[] { "PinProxy.WinDivert.exe", "WinDivert.dll", "WinDivert64.sys" })
        {
            if (!File.Exists(Path.Combine(directory, file)))
            {
                ShowError($"程序目录缺少 {file}，请解压完整的 PinProxy 软件包。");
                return;
            }
        }

        var eventName = $@"Local\PinProxyStop_{Guid.NewGuid():N}";
        var readyName = $@"Local\PinProxyReady_{Guid.NewGuid():N}";
        var startInfo = new ProcessStartInfo
        {
            FileName = Path.Combine(directory, "PinProxy.WinDivert.exe"),
            WorkingDirectory = directory,
            UseShellExecute = false,
            CreateNoWindow = true,
            RedirectStandardError = true,
            RedirectStandardOutput = true,
            ArgumentList =
            {
                "--proxy", endpoint.ToString(),
                "--processes=" + string.Join(';', _config.SelectedProcessNames),
                "--proxy-port", _config.WinDivertReflectionPort.ToString(CultureInfo.InvariantCulture),
                "--log", TrayConfigStore.WinDivertLogPath,
                "--windivert-dir", directory,
                "--stop-event", eventName,
                "--ready-event", readyName
            }
        };

        try
        {
            _job = new BackendJob();
            _stopEvent = new EventWaitHandle(false, EventResetMode.ManualReset, eventName);
            _readyEvent = new EventWaitHandle(false, EventResetMode.ManualReset, readyName);
            _backend = Process.Start(startInfo) ?? throw new InvalidOperationException("无法创建后端进程。");
            _job.Attach(_backend);
            // Normal messages are already written to the log by the backend itself.
            _backend.ErrorDataReceived += (_, e) => AppendError(e.Data);
            _backend.BeginErrorReadLine();
            _backend.BeginOutputReadLine();
            _startTicks = Environment.TickCount64;
            _monitor.Start();
            _notifyIcon.Text = "PinProxy · 代理启动中";
        }
        catch (Exception ex) when (ex is InvalidOperationException or Win32Exception or IOException or UnauthorizedAccessException)
        {
            StopBackend();
            ShowError($"启动代理失败。\n{ex.Message}");
        }
    }

    private bool StopBackend()
    {
        try
        {
            if (_backend is { HasExited: false } process)
            {
                _stopEvent?.Set();
                if (!process.WaitForExit(5000))
                {
                    process.Kill();
                    if (!process.WaitForExit(3000))
                    {
                        ShowError("后端仍在停止，请稍后重试。");
                        return false;
                    }
                }
            }
        }
        catch (Exception ex) when (ex is InvalidOperationException or Win32Exception or IOException)
        {
            if (IsBackendAlive)
            {
                ShowError($"停止代理失败。\n{ex.Message}");
                return false;
            }
        }

        ReleaseBackend();
        return true;
    }

    private void CheckBackend()
    {
        if (_backend is not { HasExited: true } process)
        {
            if (_readyEvent is null) return;
            if (_readyEvent.WaitOne(0))
            {
                _readyEvent.Dispose();
                _readyEvent = null;
                _notifyIcon.Text = $"PinProxy · 代理运行中 · 已选 {_config.SelectedProcessNames.Count} 项";
            }
            else if (Environment.TickCount64 - _startTicks >= 15_000 && StopBackend())
            {
                AppendError("WinDivert backend did not signal readiness within 15 seconds.");
                ShowError("代理启动超时，已停止后端。请检查驱动与后端日志。");
            }
            return;
        }

        var exitCode = process.ExitCode;
        ReleaseBackend();
        AppendError($"WinDivert backend exited with code {exitCode}");
        _notifyIcon.ShowBalloonTip(5000, "PinProxy", $"代理已退出，退出码 {exitCode}。请查看后端日志。", ToolTipIcon.Warning);
    }

    private void ReleaseBackend()
    {
        _monitor.Stop();
        _backend?.Dispose();
        _backend = null;
        _stopEvent?.Dispose();
        _stopEvent = null;
        _readyEvent?.Dispose();
        _readyEvent = null;
        _job?.Dispose();
        _job = null;
        _notifyIcon.Text = "PinProxy";
    }

    private static void AppendError(string? line)
    {
        if (line is null) return;
        try
        {
            File.AppendAllText(TrayConfigStore.WinDivertLogPath, $"[{DateTime.Now:yyyy-MM-dd HH:mm:ss}] {line}\n");
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            // Logging must never break proxy control.
        }
    }

    private static void OpenLog()
    {
        if (File.Exists(TrayConfigStore.WinDivertLogPath))
        {
            OpenPath(TrayConfigStore.WinDivertLogPath);
        }
        else
        {
            MessageBox.Show("尚未生成后端日志。", "PinProxy", MessageBoxButtons.OK, MessageBoxIcon.Information);
        }
    }

    private static void OpenPath(string path)
    {
        try
        {
            Process.Start(new ProcessStartInfo(path) { UseShellExecute = true })?.Dispose();
        }
        catch (Exception ex) when (ex is InvalidOperationException or Win32Exception)
        {
            ShowError($"打开失败。\n{ex.Message}");
        }
    }

    private static void ShowError(string message)
    {
        MessageBox.Show(message, "PinProxy", MessageBoxButtons.OK, MessageBoxIcon.Error);
    }

    protected override void Dispose(bool disposing)
    {
        if (disposing && !_disposed)
        {
            _disposed = true;
            StopBackend();
            _monitor.Dispose();
            _notifyIcon.Dispose();
            _menu.Dispose();
            _appIcon.Dispose();
        }

        base.Dispose(disposing);
    }
}
