namespace PinProxy.Core;

// The draft selection survives list filtering and process exits until the user applies it.
public sealed class ProcessSelection
{
    private readonly SortedSet<string> _selected = new(StringComparer.OrdinalIgnoreCase);
    private readonly Dictionary<string, int> _instances = new(StringComparer.OrdinalIgnoreCase);

    public ProcessSelection(IEnumerable<string> selected)
    {
        foreach (var name in selected)
        {
            SetChecked(name, true);
        }
    }

    public IReadOnlyCollection<string> Selected => _selected;

    public void Refresh(IEnumerable<string> runningNames)
    {
        _instances.Clear();
        foreach (var process in runningNames)
        {
            var name = ProcessNameRules.NormalizeProcessName(process);
            if (ProcessNameRules.IsSelectable(name))
            {
                _instances[name] = _instances.GetValueOrDefault(name) + 1;
            }
        }
    }

    public IEnumerable<ProcessChoice> Filter(string query, bool selectedOnly = false)
    {
        var search = query.Trim();
        var names = selectedOnly ? _selected : _selected.Concat(_instances.Keys.Order(StringComparer.OrdinalIgnoreCase));
        return names
            .Distinct(StringComparer.OrdinalIgnoreCase)
            .Where(name => name.Contains(search, StringComparison.OrdinalIgnoreCase))
            .Select(name => new ProcessChoice(name, _instances.GetValueOrDefault(name), _selected.Contains(name)));
    }

    public void SetChecked(string name, bool selected)
    {
        var normalized = ProcessNameRules.NormalizeProcessName(name);
        if (!selected)
        {
            _selected.Remove(normalized);
        }
        else if (ProcessNameRules.IsSelectable(normalized))
        {
            _selected.Add(normalized);
        }
    }

    public bool TryAdd(string input, out string? error)
    {
        if (!ProcessNameRules.TryParseSelection(input, out var names, out error))
        {
            return false;
        }

        _selected.UnionWith(names);
        return true;
    }

    public void Clear() => _selected.Clear();
}

public sealed record ProcessChoice(string Name, int Instances, bool Selected);
