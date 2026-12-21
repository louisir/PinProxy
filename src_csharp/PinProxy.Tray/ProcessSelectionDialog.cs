using System.ComponentModel;
using System.Diagnostics;
using PinProxy.Core;

namespace PinProxy.Tray;

internal sealed class ProcessSelectionDialog : Form
{
    private readonly ProcessSelection _draft;
    private readonly TextBox _search = new() { PlaceholderText = "搜索进程名", Dock = DockStyle.Fill };
    private readonly CheckBox _selectedOnly = new() { Text = "只看已选", AutoSize = true, Anchor = AnchorStyles.Left };
    private readonly TextBox _manual = new()
    {
        PlaceholderText = "输入 exe 名或路径，多个用英文分号隔开",
        Dock = DockStyle.Fill
    };
    private readonly CheckedListBox _choices = new()
    {
        Dock = DockStyle.Fill,
        CheckOnClick = true,
        HorizontalScrollbar = true,
        IntegralHeight = false
    };
    private readonly Label _status = new() { AutoSize = true, Anchor = AnchorStyles.Left };

    public List<string> SelectedNames => _draft.Selected.ToList();

    public ProcessSelectionDialog(IEnumerable<string> selected, Icon icon)
    {
        _draft = new ProcessSelection(selected);
        Text = "PinProxy · 选择代理进程";
        Icon = icon;
        StartPosition = FormStartPosition.CenterScreen;
        AutoScaleDimensions = new SizeF(96, 96);
        AutoScaleMode = AutoScaleMode.Dpi;
        ClientSize = new Size(500, 520);
        MinimumSize = new Size(420, 370);
        MinimizeBox = false;
        MaximizeBox = false;

        var layout = new TableLayoutPanel
        {
            Dock = DockStyle.Fill, Padding = new Padding(12), ColumnCount = 3, RowCount = 5
        };
        layout.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
        layout.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
        layout.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
        layout.RowStyles.Add(new RowStyle(SizeType.AutoSize));
        layout.RowStyles.Add(new RowStyle(SizeType.AutoSize));
        layout.RowStyles.Add(new RowStyle(SizeType.Percent, 100));
        layout.RowStyles.Add(new RowStyle(SizeType.AutoSize));
        layout.RowStyles.Add(new RowStyle(SizeType.AutoSize));

        var hint = new Label
        {
            Text = "按文件名匹配所有同名实例。勾选多个进程后，点击“应用”保存。",
            AutoSize = true, Dock = DockStyle.Fill, Padding = new Padding(0, 0, 0, 6)
        };
        layout.Controls.Add(hint, 0, 0);
        layout.SetColumnSpan(hint, 3);

        var refresh = new Button { Text = "刷新", AutoSize = true };
        layout.Controls.Add(_search, 0, 1);
        layout.Controls.Add(_selectedOnly, 1, 1);
        layout.Controls.Add(refresh, 2, 1);
        layout.Controls.Add(_choices, 0, 2);
        layout.SetColumnSpan(_choices, 3);

        var add = new Button { Text = "添加", AutoSize = true };
        layout.Controls.Add(_manual, 0, 3);
        layout.SetColumnSpan(_manual, 2);
        layout.Controls.Add(add, 2, 3);

        var clear = new Button { Text = "清空选择", AutoSize = true };
        var apply = new Button { Text = "应用", AutoSize = true };
        var cancel = new Button { Text = "取消", AutoSize = true, DialogResult = DialogResult.Cancel };
        var actions = new FlowLayoutPanel
        {
            AutoSize = true, Dock = DockStyle.Fill, WrapContents = false, FlowDirection = FlowDirection.RightToLeft
        };
        actions.Controls.AddRange([cancel, apply, clear, _status]);
        layout.Controls.Add(actions, 0, 4);
        layout.SetColumnSpan(actions, 3);
        Controls.Add(layout);
        AcceptButton = apply;
        CancelButton = cancel;

        refresh.Click += (_, _) => RefreshProcesses();
        _search.TextChanged += (_, _) => RenderChoices();
        _selectedOnly.CheckedChanged += (_, _) => RenderChoices();
        clear.Click += (_, _) =>
        {
            _draft.Clear();
            _manual.Clear();
            RenderChoices();
        };
        add.Click += (_, _) => AddManualNames();
        _manual.Enter += (_, _) => AcceptButton = add;
        _manual.Leave += (_, _) => AcceptButton = apply;
        apply.Click += (_, _) =>
        {
            if (string.IsNullOrWhiteSpace(_manual.Text) || AddManualNames())
            {
                DialogResult = DialogResult.OK;
            }
        };
        _choices.Format += (_, e) =>
        {
            if (e.ListItem is ProcessChoice choice)
            {
                var state = choice.Instances == 0 ? "未运行" : $"{choice.Instances} 个实例";
                e.Value = $"{choice.Name}   ·   {state}";
            }
        };
        _choices.FormattingEnabled = true;
        RefreshProcesses();
    }

    private void RefreshProcesses()
    {
        var names = new List<string>();
        foreach (var process in Process.GetProcesses())
        {
            using (process)
            {
                try
                {
                    // ProcessName omits the final .exe, even for foo.exe.exe.
                    if (process.Id > 4)
                    {
                        names.Add(process.ProcessName + ".exe");
                    }
                }
                catch (Exception ex) when (ex is InvalidOperationException or Win32Exception)
                {
                    // The process exited or became inaccessible during enumeration.
                }
            }
        }

        _draft.Refresh(names);
        RenderChoices();
    }

    private bool AddManualNames()
    {
        if (!_draft.TryAdd(_manual.Text, out var error))
        {
            MessageBox.Show(this, error, "PinProxy", MessageBoxButtons.OK, MessageBoxIcon.Warning);
            _manual.Focus();
            return false;
        }

        _manual.Clear();
        if (_search.TextLength == 0)
        {
            RenderChoices();
        }
        else
        {
            _search.Clear();
        }
        return true;
    }

    private void RenderChoices()
    {
        _choices.ItemCheck -= OnItemCheck;
        _choices.BeginUpdate();
        try
        {
            _choices.Items.Clear();
            foreach (var item in _draft.Filter(_search.Text, _selectedOnly.Checked))
            {
                _choices.Items.Add(item, item.Selected);
            }
        }
        finally
        {
            _choices.EndUpdate();
            _choices.ItemCheck += OnItemCheck;
        }

        UpdateCount();
    }

    private void OnItemCheck(object? sender, ItemCheckEventArgs e)
    {
        var item = (ProcessChoice)_choices.Items[e.Index];
        _draft.SetChecked(item.Name, e.NewValue == CheckState.Checked);
        UpdateCount();
        if (_selectedOnly.Checked)
        {
            // CheckedListBox commits its internal check state after ItemCheck returns.
            BeginInvoke(RenderChoices);
        }
    }

    private void UpdateCount() => _status.Text = $"已选 {_draft.Selected.Count} 项";
}
