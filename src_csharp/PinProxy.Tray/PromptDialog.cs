namespace PinProxy.Tray;

internal sealed class PromptDialog : Form
{
    private readonly TextBox _textBox;

    private PromptDialog(string title, string label, string value)
    {
        Text = $"PinProxy · {title}";
        ShowIcon = false;
        FormBorderStyle = FormBorderStyle.FixedDialog;
        StartPosition = FormStartPosition.CenterScreen;
        MinimizeBox = false;
        MaximizeBox = false;
        ShowInTaskbar = false;
        ClientSize = new Size(420, 132);

        var labelControl = new Label
        {
            AutoSize = true,
            Left = 12,
            Top = 16,
            Text = label
        };

        _textBox = new TextBox
        {
            Left = 12,
            Top = 42,
            Width = 396,
            Text = value
        };

        var okButton = new Button
        {
            DialogResult = DialogResult.OK,
            Left = 252,
            Top = 86,
            Text = "确定",
            Width = 75
        };

        var cancelButton = new Button
        {
            DialogResult = DialogResult.Cancel,
            Left = 333,
            Top = 86,
            Text = "取消",
            Width = 75
        };

        Controls.Add(labelControl);
        Controls.Add(_textBox);
        Controls.Add(okButton);
        Controls.Add(cancelButton);

        AcceptButton = okButton;
        CancelButton = cancelButton;
    }

    public static string? Show(string title, string label, string value)
    {
        using var dialog = new PromptDialog(title, label, value);
        return dialog.ShowDialog() == DialogResult.OK ? dialog._textBox.Text.Trim() : null;
    }
}
