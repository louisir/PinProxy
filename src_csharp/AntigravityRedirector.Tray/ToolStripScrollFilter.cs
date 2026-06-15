using System.Reflection;

namespace AntigravityRedirector.Tray;

/// <summary>
/// Routes mouse wheel input to the same internal scroll path used by ToolStripDropDownMenu scroll buttons.
/// </summary>
internal sealed class ToolStripScrollFilter : IMessageFilter, IDisposable
{
    private const int WmMouseMove = 0x0200;
    private const int WmMouseWheel = 0x020A;
    private const int WheelDelta = 120;

    private IntPtr _activeHwnd;
    private ToolStripDropDownMenu? _activeMenu;
    private int _wheelRemainder;
    private bool _disposed;

    private static bool _scrollInvokerInitialized;
    private static ScrollButtonInvoker? _scrollInvoker;
    private static bool _scrollButtonEnabledInvokerInitialized;
    private static ScrollButtonEnabledInvoker? _scrollButtonEnabledInvoker;

    public bool PreFilterMessage(ref Message m)
    {
        try
        {
            return PreFilterMessageCore(ref m);
        }
        catch (Exception ex) when (ex is ArgumentException or InvalidOperationException or MemberAccessException or ObjectDisposedException or TargetInvocationException)
        {
            return m.Msg == WmMouseWheel;
        }
    }

    private bool PreFilterMessageCore(ref Message m)
    {
        if (_disposed)
        {
            return false;
        }

        if (m.Msg == WmMouseMove)
        {
            SetActiveMenuFromHandle(m.HWnd);
            return false;
        }

        if (m.Msg != WmMouseWheel)
        {
            return false;
        }

        var dropDown = ResolveDropDown(m.HWnd);
        if (!IsScrollableDropDown(dropDown))
        {
            return false;
        }

        if (!ReferenceEquals(dropDown, _activeMenu))
        {
            _activeMenu = dropDown;
            _wheelRemainder = 0;
        }

        var delta = unchecked((short)((m.WParam.ToInt64() >> 16) & 0xFFFF));
        _wheelRemainder += delta;
        var notches = _wheelRemainder / WheelDelta;
        _wheelRemainder %= WheelDelta;

        if (notches == 0)
        {
            return true;
        }

        var scrollUp = notches > 0;
        for (var i = 0; i < Math.Abs(notches); i++)
        {
            if (!TryScrollButtonStep(dropDown!, scrollUp))
            {
                return false;
            }
        }

        return true;
    }

    private void SetActiveMenuFromHandle(IntPtr hwnd)
    {
        if (_activeHwnd == hwnd)
        {
            return;
        }

        _activeHwnd = hwnd;
        _activeMenu = ResolveDropDown(hwnd);
        _wheelRemainder = 0;
    }

    private ToolStripDropDownMenu? ResolveDropDown(IntPtr hwnd)
    {
        var control = Control.FromHandle(hwnd) ?? Control.FromChildHandle(hwnd);
        while (control is not null)
        {
            if (control is ToolStripDropDownMenu dropDown)
            {
                return dropDown;
            }

            control = control.Parent;
        }

        return IsScrollableDropDown(_activeMenu) ? _activeMenu : null;
    }

    private static bool IsScrollableDropDown(ToolStripDropDownMenu? dropDown)
    {
        return dropDown is { IsDisposed: false, Visible: true } &&
            dropDown.Items.Count > 0 &&
            dropDown.DisplayRectangle.Height < dropDown.PreferredSize.Height;
    }

    private static bool TryScrollButtonStep(ToolStripDropDownMenu dropDown, bool scrollUp)
    {
        if (!IsScrollButtonEnabled(dropDown, scrollUp))
        {
            return true;
        }

        EnsureScrollInvoker();
        if (_scrollInvoker is null)
        {
            return false;
        }

        try
        {
            _scrollInvoker(dropDown, scrollUp);
        }
        catch (Exception ex) when (ex is ArgumentException or InvalidOperationException or MemberAccessException or ObjectDisposedException or TargetInvocationException)
        {
            return true;
        }

        return true;
    }

    private static bool IsScrollButtonEnabled(ToolStripDropDownMenu dropDown, bool scrollUp)
    {
        EnsureScrollButtonEnabledInvoker();
        return _scrollButtonEnabledInvoker?.Invoke(dropDown, scrollUp) ?? true;
    }

    private static void EnsureScrollInvoker()
    {
        if (_scrollInvokerInitialized)
        {
            return;
        }

        _scrollInvokerInitialized = true;
        var method = typeof(ToolStripDropDownMenu).GetMethod(
            "ScrollInternal",
            BindingFlags.NonPublic | BindingFlags.Instance,
            binder: null,
            types: [typeof(bool)],
            modifiers: null);

        if (method is null)
        {
            return;
        }

        try
        {
            _scrollInvoker = method.CreateDelegate<ScrollButtonInvoker>();
        }
        catch (ArgumentException)
        {
            _scrollInvoker = (dropDown, scrollUp) => method.Invoke(dropDown, [scrollUp]);
        }
        catch (MemberAccessException)
        {
            _scrollInvoker = (dropDown, scrollUp) => method.Invoke(dropDown, [scrollUp]);
        }
    }

    private static void EnsureScrollButtonEnabledInvoker()
    {
        if (_scrollButtonEnabledInvokerInitialized)
        {
            return;
        }

        _scrollButtonEnabledInvokerInitialized = true;
        var flags = BindingFlags.NonPublic | BindingFlags.Instance;
        var upProperty = typeof(ToolStripDropDownMenu).GetProperty("UpScrollButton", flags);
        var downProperty = typeof(ToolStripDropDownMenu).GetProperty("DownScrollButton", flags);
        if (upProperty is null || downProperty is null)
        {
            return;
        }

        _scrollButtonEnabledInvoker = (dropDown, scrollUp) =>
        {
            try
            {
                var item = (scrollUp ? upProperty.GetValue(dropDown) : downProperty.GetValue(dropDown)) as ToolStripItem;
                return item?.Enabled ?? true;
            }
            catch (Exception ex) when (ex is ArgumentException or InvalidOperationException or MemberAccessException or ObjectDisposedException or TargetInvocationException)
            {
                return true;
            }
        };
    }

    public void Dispose()
    {
        _disposed = true;
    }

    private delegate void ScrollButtonInvoker(ToolStripDropDownMenu dropDown, bool scrollUp);

    private delegate bool ScrollButtonEnabledInvoker(ToolStripDropDownMenu dropDown, bool scrollUp);
}
