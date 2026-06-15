using System.Diagnostics;
using System.Security.Principal;
using AntigravityRedirector.Core;

namespace AntigravityRedirector.Tray;

internal sealed class TrayApplicationContext : ApplicationContext
{
    private readonly NotifyIcon _notifyIcon;
    private readonly ContextMenuStrip _menu;
    private readonly object _logLock = new();
    private readonly Icon _appIcon;
    private TrayConfig _config;
    private Process? _winDivertProcess;
    private System.Windows.Forms.Timer? _autoStartTimer;
    private bool _isExiting;

    public TrayApplicationContext()
    {
        _config = TrayConfigStore.Load();
        _menu = new ContextMenuStrip();
        _menu.Opening += (_, _) => RebuildMenu();
        _appIcon = LoadApplicationIcon();

        _notifyIcon = new NotifyIcon
        {
            Icon = _appIcon,
            Text = "Antigravity Redirector",
            ContextMenuStrip = _menu,
            Visible = true
        };

        RebuildMenu();

        if (_config.AutoStartWinDivertBackend)
        {
            BeginInvokeStart();
        }
    }

    private void RebuildMenu()
    {
        _menu.Items.Clear();

        _menu.Items.Add(new ToolStripMenuItem(BuildStatusText()) { Enabled = false });
        _menu.Items.Add(new ToolStripSeparator());

        var toggleItem = new ToolStripMenuItem("启用自研 WinDivert 后端", null, (_, _) => ToggleWinDivertBackend())
        {
            Checked = IsWinDivertBackendRunning()
        };
        _menu.Items.Add(toggleItem);

        var restartItem = new ToolStripMenuItem("重启自研 WinDivert 后端", null, (_, _) => RestartWinDivertBackend())
        {
            Enabled = IsWinDivertBackendRunning()
        };
        _menu.Items.Add(restartItem);

        if (!IsAdministrator())
        {
            _menu.Items.Add(new ToolStripMenuItem("以管理员身份重启托盘程序", null, (_, _) => RestartAsAdministrator()));
        }

        _menu.Items.Add(new ToolStripSeparator());
        _menu.Items.Add(BuildProcessMenu());

        _menu.Items.Add(new ToolStripMenuItem("刷新进程列表", null, (_, _) => RebuildMenu()));
        _menu.Items.Add(new ToolStripMenuItem("手动添加进程名...", null, (_, _) => AddProcessName()));
        _menu.Items.Add(new ToolStripMenuItem("清空代理进程选择", null, (_, _) => ClearSelectedProcesses())
        {
            Enabled = _config.SelectedProcessNames.Count > 0
        });

        _menu.Items.Add(new ToolStripSeparator());
        _menu.Items.Add(new ToolStripMenuItem($"代理端点: {_config.Proxy}", null, (_, _) => SetProxyEndpoint()));

        var autoStartItem = new ToolStripMenuItem("启动托盘时自动启用自研后端", null, (_, _) => ToggleAutoStart())
        {
            Checked = _config.AutoStartWinDivertBackend
        };
        _menu.Items.Add(autoStartItem);

        _menu.Items.Add(new ToolStripMenuItem($"本地反射端口: {_config.WinDivertReflectionPort}", null, (_, _) => SetWinDivertReflectionPort()));
        _menu.Items.Add(new ToolStripMenuItem("选择自研后端 exe...", null, (_, _) => SelectWinDivertBackendPath()));
        _menu.Items.Add(new ToolStripMenuItem("选择 WinDivert 运行时目录...", null, (_, _) => SelectWinDivertRuntimeDirectory()));
        _menu.Items.Add(new ToolStripMenuItem("打开 WinDivert 后端日志", null, (_, _) => OpenWinDivertLogFile()));
        _menu.Items.Add(new ToolStripMenuItem("打开配置目录", null, (_, _) => OpenConfigDirectory()));

        _menu.Items.Add(new ToolStripSeparator());
        _menu.Items.Add(new ToolStripMenuItem("退出", null, (_, _) => ExitApplication()));
    }

    private ToolStripMenuItem BuildProcessMenu()
    {
        var processMenu = new ToolStripMenuItem("走代理的进程");
        var selected = new HashSet<string>(_config.SelectedProcessNames, StringComparer.OrdinalIgnoreCase);
        var running = GetRunningProcesses();
        var runningNames = running.Select(process => process.ProcessName).ToHashSet(StringComparer.OrdinalIgnoreCase);

        foreach (var processName in selected.Where(processName => !runningNames.Contains(processName)).Order(StringComparer.OrdinalIgnoreCase))
        {
            processMenu.DropDownItems.Add(BuildProcessItem(processName, true, "未运行"));
        }

        if (processMenu.DropDownItems.Count > 0 && running.Count > 0)
        {
            processMenu.DropDownItems.Add(new ToolStripSeparator());
        }

        foreach (var entry in running)
        {
            processMenu.DropDownItems.Add(BuildProcessItem(entry.ProcessName, selected.Contains(entry.ProcessName), $"{entry.Count} 个实例"));
        }

        if (processMenu.DropDownItems.Count == 0)
        {
            processMenu.DropDownItems.Add(new ToolStripMenuItem("未发现运行进程") { Enabled = false });
        }

        return processMenu;
    }

    private ToolStripMenuItem BuildProcessItem(string processName, bool isSelected, string suffix)
    {
        var item = new ToolStripMenuItem($"{processName} ({suffix})", null, (_, _) => ToggleProcess(processName))
        {
            Checked = isSelected
        };
        return item;
    }

    private void ToggleProcess(string processName)
    {
        processName = ProcessNameRules.NormalizeProcessName(processName);
        var existing = _config.SelectedProcessNames.FirstOrDefault(item => string.Equals(item, processName, StringComparison.OrdinalIgnoreCase));
        if (existing is null)
        {
            _config.SelectedProcessNames.Add(processName);
        }
        else
        {
            _config.SelectedProcessNames.Remove(existing);
        }

        SaveConfigAndApply();
    }

    private void AddProcessName()
    {
        var value = PromptDialog.Show("添加进程名", "进程 exe 名:", "Antigravity.exe");
        if (string.IsNullOrWhiteSpace(value))
        {
            return;
        }

        var processName = ProcessNameRules.NormalizeProcessName(value);
        if (!_config.SelectedProcessNames.Contains(processName, StringComparer.OrdinalIgnoreCase))
        {
            _config.SelectedProcessNames.Add(processName);
            SaveConfigAndApply();
        }
    }

    private void ClearSelectedProcesses()
    {
        if (_config.SelectedProcessNames.Count == 0)
        {
            return;
        }

        _config.SelectedProcessNames.Clear();
        SaveConfigAndApply();
    }

    private void SetProxyEndpoint()
    {
        var value = PromptDialog.Show("设置代理端点", "SOCKS/HTTP 代理:", _config.Proxy);
        if (string.IsNullOrWhiteSpace(value))
        {
            return;
        }

        if (!ProxyEndpoint.TryParse(value, "socks5", out var endpoint, out var error) || endpoint is null)
        {
            ShowError(error ?? "代理端点无效。");
            return;
        }

        _config.Proxy = endpoint.ToString();
        SaveConfigAndApply();
    }

    private void ToggleAutoStart()
    {
        _config.AutoStartWinDivertBackend = !_config.AutoStartWinDivertBackend;
        TrayConfigStore.Save(_config);
    }

    private void SetWinDivertReflectionPort()
    {
        var value = PromptDialog.Show("设置本地反射端口", "本地 TCP 反射端口:", _config.WinDivertReflectionPort.ToString());
        if (string.IsNullOrWhiteSpace(value))
        {
            return;
        }

        if (!ushort.TryParse(value, out var port) || port == 0)
        {
            ShowError("端口必须是 1-65535 的数字。");
            return;
        }

        _config.WinDivertReflectionPort = port;
        SaveConfigAndApply();
    }

    private void SelectWinDivertBackendPath()
    {
        using var dialog = new OpenFileDialog
        {
            Title = "选择 antigravity-redirector-windivert.exe",
            Filter = "antigravity-redirector-windivert.exe|antigravity-redirector-windivert.exe|Executable files (*.exe)|*.exe|All files (*.*)|*.*",
            CheckFileExists = true
        };

        if (dialog.ShowDialog() != DialogResult.OK)
        {
            return;
        }

        _config.WinDivertBackendPath = dialog.FileName;
        SaveConfigAndApply();
    }

    private void SelectWinDivertRuntimeDirectory()
    {
        using var dialog = new FolderBrowserDialog
        {
            Description = "选择包含 WinDivert.dll 和 WinDivert64.sys 的目录",
            UseDescriptionForTitle = true
        };

        if (dialog.ShowDialog() != DialogResult.OK)
        {
            return;
        }

        if (!IsValidWinDivertRuntimeDirectory(dialog.SelectedPath))
        {
            ShowError("所选目录缺少 WinDivert.dll 或 WinDivert64.sys。");
            return;
        }

        _config.WinDivertRuntimeDirectory = dialog.SelectedPath;
        SaveConfigAndApply();
    }

    private void SaveConfigAndApply()
    {
        TrayConfigStore.Save(_config);

        if (IsWinDivertBackendRunning())
        {
            RestartWinDivertBackend();
        }
    }

    private void ToggleWinDivertBackend()
    {
        if (IsWinDivertBackendRunning())
        {
            StopWinDivertBackend();
            return;
        }

        StartWinDivertBackend();
    }

    private void RestartWinDivertBackend()
    {
        StopWinDivertBackend();
        StartWinDivertBackend();
    }

    private void StartWinDivertBackend()
    {
        if (_config.SelectedProcessNames.Count == 0)
        {
            ShowError("至少勾选一个需要走代理的进程。");
            return;
        }

        if (!IsAdministrator())
        {
            ShowError("自研 WinDivert 后端需要管理员权限。请右键菜单选择“以管理员身份重启托盘程序”。");
            return;
        }

        if (!ProxyEndpoint.TryParse(_config.Proxy, "socks5", out var endpoint, out var error) || endpoint is null)
        {
            ShowError(error ?? "代理端点无效。");
            return;
        }

        var backendPath = ResolveWinDivertBackendPath();
        if (backendPath is null)
        {
            ShowError("未找到 antigravity-redirector-windivert.exe。请发布完整包，或在菜单中手动选择后端 exe。");
            return;
        }

        var runtimeDirectory = ResolveWinDivertRuntimeDirectory(backendPath);
        if (runtimeDirectory is null)
        {
            ShowError("未找到 WinDivert.dll 和 WinDivert64.sys。请把官方 WinDivert 运行时文件放到发布目录，或在菜单中选择 WinDivert 运行时目录。");
            return;
        }

        var startInfo = new ProcessStartInfo
        {
            FileName = backendPath,
            WorkingDirectory = Path.GetDirectoryName(backendPath) ?? AppContext.BaseDirectory,
            UseShellExecute = false,
            CreateNoWindow = true,
            RedirectStandardError = true,
            RedirectStandardOutput = true
        };
        startInfo.ArgumentList.Add("--proxy");
        startInfo.ArgumentList.Add(endpoint.ToString());
        startInfo.ArgumentList.Add("--processes");
        startInfo.ArgumentList.Add(string.Join(';', _config.SelectedProcessNames));
        startInfo.ArgumentList.Add("--proxy-port");
        startInfo.ArgumentList.Add(_config.WinDivertReflectionPort.ToString());
        startInfo.ArgumentList.Add("--log");
        startInfo.ArgumentList.Add(TrayConfigStore.WinDivertLogPath);
        startInfo.ArgumentList.Add("--windivert-dir");
        startInfo.ArgumentList.Add(runtimeDirectory);

        try
        {
            _winDivertProcess = Process.Start(startInfo);
            if (_winDivertProcess is null)
            {
                ShowError("启动自研 WinDivert 后端失败。");
                return;
            }

            _winDivertProcess.EnableRaisingEvents = true;
            _winDivertProcess.Exited += (_, _) => OnWinDivertBackendExited();
            _winDivertProcess.OutputDataReceived += (_, e) => AppendLogLine(TrayConfigStore.WinDivertLogPath, e.Data);
            _winDivertProcess.ErrorDataReceived += (_, e) => AppendLogLine(TrayConfigStore.WinDivertLogPath, e.Data);
            _winDivertProcess.BeginOutputReadLine();
            _winDivertProcess.BeginErrorReadLine();
            _notifyIcon.Text = "Antigravity Redirector - WinDivert 运行中";
            RebuildMenu();
        }
        catch (Exception ex) when (ex is InvalidOperationException or System.ComponentModel.Win32Exception or IOException)
        {
            ShowError($"启动自研 WinDivert 后端失败: {ex.Message}");
        }
    }

    private void StopWinDivertBackend()
    {
        var process = _winDivertProcess;
        _winDivertProcess = null;

        if (process is null)
        {
            RebuildMenu();
            return;
        }

        try
        {
            if (!process.HasExited)
            {
                process.Kill(entireProcessTree: true);
                process.WaitForExit(3000);
            }
        }
        catch (Exception ex) when (ex is InvalidOperationException or System.ComponentModel.Win32Exception)
        {
            ShowError($"停止自研 WinDivert 后端失败: {ex.Message}");
        }
        finally
        {
            process.Dispose();
            _notifyIcon.Text = "Antigravity Redirector";
            RebuildMenu();
        }
    }

    private string? ResolveWinDivertBackendPath()
    {
        if (!string.IsNullOrWhiteSpace(_config.WinDivertBackendPath))
        {
            var configured = Environment.ExpandEnvironmentVariables(_config.WinDivertBackendPath);
            if (File.Exists(configured))
            {
                return Path.GetFullPath(configured);
            }
        }

        var sideBySide = Path.Combine(AppContext.BaseDirectory, "antigravity-redirector-windivert.exe");
        if (File.Exists(sideBySide))
        {
            return sideBySide;
        }

        return null;
    }

    private string? ResolveWinDivertRuntimeDirectory(string backendPath)
    {
        if (!string.IsNullOrWhiteSpace(_config.WinDivertRuntimeDirectory))
        {
            var configured = Environment.ExpandEnvironmentVariables(_config.WinDivertRuntimeDirectory);
            if (IsValidWinDivertRuntimeDirectory(configured))
            {
                return Path.GetFullPath(configured);
            }
        }

        var backendDirectory = Path.GetDirectoryName(backendPath);
        if (!string.IsNullOrWhiteSpace(backendDirectory) && IsValidWinDivertRuntimeDirectory(backendDirectory))
        {
            return backendDirectory;
        }

        var toolDirectory = Path.Combine(AppContext.BaseDirectory, "tools", "windivert");
        if (IsValidWinDivertRuntimeDirectory(toolDirectory))
        {
            return toolDirectory;
        }

        return null;
    }

    private static bool IsValidWinDivertRuntimeDirectory(string directory)
    {
        return Directory.Exists(directory) &&
            File.Exists(Path.Combine(directory, "WinDivert.dll")) &&
            File.Exists(Path.Combine(directory, "WinDivert64.sys"));
    }

    private void OnWinDivertBackendExited()
    {
        if (_isExiting)
        {
            return;
        }

        var exitCode = TryGetWinDivertExitCode();
        AppendLogLine(TrayConfigStore.WinDivertLogPath, $"[{DateTime.Now:yyyy-MM-dd HH:mm:ss}] WinDivert backend exited with code {exitCode}");
        _winDivertProcess?.Dispose();
        _winDivertProcess = null;

        void UpdateUi()
        {
            if (exitCode != 0)
            {
                _notifyIcon.ShowBalloonTip(5000, "Antigravity Redirector", $"自研 WinDivert 后端已退出，退出码 {exitCode}。", ToolTipIcon.Warning);
            }

            RebuildMenu();
        }

        if (_notifyIcon.ContextMenuStrip is { IsDisposed: false, InvokeRequired: true } menu)
        {
            menu.BeginInvoke(UpdateUi);
        }
        else
        {
            UpdateUi();
        }
    }

    private int TryGetWinDivertExitCode()
    {
        try
        {
            return _winDivertProcess?.ExitCode ?? 0;
        }
        catch (InvalidOperationException)
        {
            return -1;
        }
    }

    private string BuildStatusText()
    {
        var adminText = IsAdministrator() ? "管理员" : "非管理员";
        if (IsWinDivertBackendRunning())
        {
            return $"WinDivert 后端运行中 | {adminText} | 已选 {_config.SelectedProcessNames.Count}";
        }

        return $"WinDivert 后端未运行 | {adminText} | 已选 {_config.SelectedProcessNames.Count}";
    }

    private bool IsWinDivertBackendRunning()
    {
        try
        {
            return _winDivertProcess is { HasExited: false };
        }
        catch (InvalidOperationException)
        {
            return false;
        }
    }

    private static IReadOnlyList<ProcessEntry> GetRunningProcesses()
    {
        var processNames = new List<string>();

        foreach (var process in Process.GetProcesses())
        {
            using (process)
            {
                try
                {
                    var processName = ProcessNameRules.NormalizeProcessName(process.ProcessName);
                    if (processName.Length > 0 && !IsSelfOrProxyBackend(processName))
                    {
                        processNames.Add(processName);
                    }
                }
                catch (InvalidOperationException)
                {
                    // Process exited while scanning.
                }
            }
        }

        return processNames
            .GroupBy(processName => processName, StringComparer.OrdinalIgnoreCase)
            .Select(group => new ProcessEntry(group.Key, group.Count()))
            .OrderBy(entry => entry.ProcessName, StringComparer.OrdinalIgnoreCase)
            .ToArray();
    }

    private static bool IsSelfOrProxyBackend(string processName)
    {
        return ProcessNameRules.SplitProcessNames(ProcessNameRules.DirectProxyProcesses)
            .Contains(processName, StringComparer.OrdinalIgnoreCase);
    }

    private static bool IsAdministrator()
    {
        if (!OperatingSystem.IsWindows())
        {
            return false;
        }

        using var identity = WindowsIdentity.GetCurrent();
        var principal = new WindowsPrincipal(identity);
        return principal.IsInRole(WindowsBuiltInRole.Administrator);
    }

    private static void RestartAsAdministrator()
    {
        var executable = Environment.ProcessPath ?? Application.ExecutablePath;
        var startInfo = new ProcessStartInfo
        {
            FileName = executable,
            UseShellExecute = true,
            Verb = "runas",
            WorkingDirectory = AppContext.BaseDirectory
        };

        try
        {
            Process.Start(startInfo);
            Application.ExitThread();
        }
        catch (System.ComponentModel.Win32Exception)
        {
            // User cancelled UAC.
        }
    }

    private static void OpenWinDivertLogFile()
    {
        Directory.CreateDirectory(TrayConfigStore.UserDirectory);
        if (!File.Exists(TrayConfigStore.WinDivertLogPath))
        {
            File.WriteAllText(TrayConfigStore.WinDivertLogPath, string.Empty);
        }

        Process.Start(new ProcessStartInfo
        {
            FileName = TrayConfigStore.WinDivertLogPath,
            UseShellExecute = true
        });
    }

    private static void OpenConfigDirectory()
    {
        Directory.CreateDirectory(TrayConfigStore.UserDirectory);
        Process.Start(new ProcessStartInfo
        {
            FileName = TrayConfigStore.UserDirectory,
            UseShellExecute = true
        });
    }

    private void BeginInvokeStart()
    {
        _autoStartTimer = new System.Windows.Forms.Timer { Interval = 500 };
        _autoStartTimer.Tick += (_, _) =>
        {
            _autoStartTimer?.Stop();
            _autoStartTimer?.Dispose();
            _autoStartTimer = null;
            StartWinDivertBackend();
        };
        _autoStartTimer.Start();
    }

    private static void ShowError(string message)
    {
        MessageBox.Show(message, "Antigravity Redirector", MessageBoxButtons.OK, MessageBoxIcon.Error);
    }

    private static Icon LoadApplicationIcon()
    {
        try
        {
            var executable = Environment.ProcessPath ?? Application.ExecutablePath;
            if (!string.IsNullOrWhiteSpace(executable) && File.Exists(executable))
            {
                var icon = Icon.ExtractAssociatedIcon(executable);
                if (icon is not null)
                {
                    return icon;
                }
            }
        }
        catch (Exception ex) when (ex is ArgumentException or IOException or UnauthorizedAccessException)
        {
            // Falling back to a stock icon is better than failing tray startup.
        }

        return (Icon)SystemIcons.Shield.Clone();
    }

    private void AppendLogLine(string path, string? line)
    {
        if (line is null)
        {
            return;
        }

        try
        {
            lock (_logLock)
            {
                Directory.CreateDirectory(TrayConfigStore.UserDirectory);
                File.AppendAllText(path, line + Environment.NewLine);
            }
        }
        catch (IOException)
        {
            // Logging must never break proxy control.
        }
        catch (UnauthorizedAccessException)
        {
            // Logging must never break proxy control.
        }
    }

    private void ExitApplication()
    {
        _isExiting = true;
        StopWinDivertBackend();
        _notifyIcon.Visible = false;
        _notifyIcon.Dispose();
        _appIcon.Dispose();
        _menu.Dispose();
        ExitThread();
    }

    protected override void Dispose(bool disposing)
    {
        if (disposing)
        {
            _isExiting = true;
            StopWinDivertBackend();
            _notifyIcon.Dispose();
            _appIcon.Dispose();
            _menu.Dispose();
        }

        base.Dispose(disposing);
    }

    private sealed record ProcessEntry(string ProcessName, int Count);
}
