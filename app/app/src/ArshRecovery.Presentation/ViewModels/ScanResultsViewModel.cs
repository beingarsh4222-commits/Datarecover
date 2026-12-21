using ArshRecovery.Core.Models;
using System.Collections.ObjectModel;
using System.Collections.Specialized;
using ArshRecovery.Core;
using ArshRecovery.Core.Interop;
using ArshRecovery.Presentation.Mvvm;

namespace ArshRecovery.Presentation.ViewModels;

public sealed class FolderNode : ObservableObject
{
    public string Name { get; init; } = "";
    public string FullPath { get; init; } = "";
    public ObservableCollection<FolderNode> Children { get; } = new();
    public int Count { get; set; }
    public string Display => $"{Name} ({Count})";
    private bool _expanded;
    public bool IsExpanded { get => _expanded; set => SetProperty(ref _expanded, value); }
}

public sealed class ScanResultsViewModel : PageViewModel
{
    public override string Key => "Results";
    public override string Title => "Scan Results";
    public override string Icon => "\uE8FD";

    public static readonly string[] Categories = ["All types", "Images", "Documents", "Video", "Audio", "Archives", "Other"];
    public static readonly string[] Origins = ["All results", "Filesystem", "Deep scan"];
    public const string AllStatuses = "All statuses";
    /// <summary>Status filter choices: "All statuses" followed by the display names of the engine statuses.</summary>
    public static readonly string[] StatusFilters = [AllStatuses, .. RecoveryStatuses.All.Select(RecoveryStatuses.Display)];

    private ObservableCollection<ResultItem> _items = new();
    /// <summary>Filtered view. Replaced as a whole on refresh (one UI notification, fast for large lists).</summary>
    public ObservableCollection<ResultItem> Items { get => _items; private set => SetProperty(ref _items, value); }
    public ObservableCollection<FolderNode> Folders { get; } = new();

    private string _search = "";
    private string _category = Categories[0];
    private string _origin = Origins[0];
    private string _statusFilter = AllStatuses;
    private bool _deletedOnly = true, _hideUnrecoverable, _hideDuplicates = true;
    private FolderNode? _folder;
    private ResultItem? _selected;
    private string _summary = "";
    private bool _dirty;

    // Selection bookkeeping, kept incrementally so ticking a box is O(1) even with 100k+ results.
    private readonly HashSet<ResultItem> _visible = new();
    private readonly HashSet<ResultItem> _tracked = new();
    private int _selCount, _hiddenSel, _totalFiles;
    private ulong _selBytes;
    private bool _bulk;

    public string SearchText { get => _search; set { if (SetProperty(ref _search, value ?? "")) Refresh(); } }
    public string Category { get => _category; set { if (SetProperty(ref _category, value ?? Categories[0])) Refresh(); } }
    public string Origin { get => _origin; set { if (SetProperty(ref _origin, value ?? Origins[0])) Refresh(); } }
    public string StatusFilter { get => _statusFilter; set { if (SetProperty(ref _statusFilter, value ?? AllStatuses)) Refresh(); } }
    public bool DeletedOnly { get => _deletedOnly; set { if (SetProperty(ref _deletedOnly, value)) Refresh(); } }
    public bool HideUnrecoverable { get => _hideUnrecoverable; set { if (SetProperty(ref _hideUnrecoverable, value)) Refresh(); } }
    public bool HideDuplicates { get => _hideDuplicates; set { if (SetProperty(ref _hideDuplicates, value)) Refresh(); } }
    public FolderNode? SelectedFolder
    {
        get => _folder;
        set { if (SetProperty(ref _folder, value)) { OnPropertyChanged(nameof(CurrentFolderText)); Refresh(); } }
    }
    public string CurrentFolderText => _folder is null ? "All folders" : _folder.FullPath;
    /// <summary>The highlighted (focused) row: used for preview. Independent of the recovery checkboxes.</summary>
    public ResultItem? SelectedItem { get => _selected; set { if (SetProperty(ref _selected, value)) { Session.SelectedResult = value; PreviewCommand.Raise(); } } }
    public string Summary { get => _summary; set => SetProperty(ref _summary, value); }
    public int SelectedCount => _selCount;
    public ulong SelectedBytes => _selBytes;
    public int HiddenSelectedCount => _hiddenSel;
    private double _verifyProgress;
    public double VerifyProgress { get => _verifyProgress; set => SetProperty(ref _verifyProgress, value); }

    public RelayCommand SelectAllCommand { get; }
    public RelayCommand SelectNoneCommand { get; }
    public AsyncCommand VerifySelectedCommand { get; }
    public RelayCommand RecoverSelectedCommand { get; }
    public RelayCommand PreviewCommand { get; }
    public RelayCommand ClearFolderCommand { get; }
    public RelayCommand ToggleItemCommand { get; }

    public ScanResultsViewModel(MainViewModel shell) : base(shell)
    {
        SelectAllCommand = new RelayCommand(SelectAllRecoverable);
        SelectNoneCommand = new RelayCommand(SelectNone);
        VerifySelectedCommand = new AsyncCommand(VerifySelectedAsync, () => Session.FsSession is not null, HandleError);
        RecoverSelectedCommand = new RelayCommand(RecoverSelected);
        PreviewCommand = new RelayCommand(() => Shell.Navigate("Preview"), () => SelectedItem is { IsDir: false });
        ClearFolderCommand = new RelayCommand(() => SelectedFolder = null);
        ToggleItemCommand = new RelayCommand(p => (p as ResultItem ?? SelectedItem)?.Toggle());
        Session.Results.CollectionChanged += OnResultsChanged;
    }

    private void OnResultsChanged(object? sender, NotifyCollectionChangedEventArgs e)
    {
        _dirty = true;
        if (e.Action == NotifyCollectionChangedAction.Reset)
        {
            // Cleared: a Reset carries no OldItems, so detach everything we track and recount.
            foreach (var old in _tracked) old.SelectionChanged -= OnItemSelectionChanged;
            _tracked.Clear();
            _visible.Clear();
            _selCount = 0; _selBytes = 0; _hiddenSel = 0;
            foreach (var r in Session.Results) Track(r);
            Refresh();
            return;
        }
        if (e.OldItems is not null)
            foreach (ResultItem r in e.OldItems)
            {
                if (!_tracked.Remove(r)) continue;
                r.SelectionChanged -= OnItemSelectionChanged;
                if (r.IsSelected) { _selCount--; _selBytes -= r.Size; if (!_visible.Contains(r)) _hiddenSel--; }
                _visible.Remove(r);
            }
        if (e.NewItems is not null)
            foreach (ResultItem r in e.NewItems) Track(r);
    }

    private void Track(ResultItem r)
    {
        if (!_tracked.Add(r)) return;
        r.SelectionChanged -= OnItemSelectionChanged;
        r.SelectionChanged += OnItemSelectionChanged;
        if (r.IsSelected) { _selCount++; _selBytes += r.Size; if (!_visible.Contains(r)) _hiddenSel++; }
    }

    private void OnItemSelectionChanged(ResultItem item, bool selected)
    {
        int d = selected ? 1 : -1;
        _selCount += d;
        _selBytes = selected ? _selBytes + item.Size : _selBytes - item.Size;
        if (!_visible.Contains(item)) _hiddenSel += d;
        if (!_bulk) UpdateSummary();
    }

    public override void OnNavigatedTo()
    {
        // Navigating back here keeps filters, search text, folder and ticks;
        // the list is only rebuilt when new scan results arrived meanwhile.
        if (_dirty) { BuildFolders(); Refresh(); }
        VerifySelectedCommand.Raise();
    }

    public void Refresh()
    {
        _dirty = false;
        string prefix = SelectedFolder?.FullPath ?? "";
        var list = new List<ResultItem>();
        _visible.Clear();
        _totalFiles = 0;
        _hiddenSel = 0;
        foreach (var r in Session.Results)
        {
            if (r.IsDir) continue;
            _totalFiles++;
            bool show = !(DeletedOnly && !r.Deleted)
                && !(HideUnrecoverable && !r.IsRecoverable)
                && !(HideDuplicates && r.Duplicate)
                && (Origin == Origins[0] || r.Origin == Origin)
                && (Category == Categories[0] || r.Category == Category)
                && (StatusFilter == AllStatuses || r.RecoveryStatusText == StatusFilter)
                && (prefix.Length == 0 || (r.Folder + "\\").StartsWith(prefix + "\\", StringComparison.OrdinalIgnoreCase))
                && (SearchText.Length == 0 || r.Name.Contains(SearchText, StringComparison.OrdinalIgnoreCase) ||
                    r.Path.Contains(SearchText, StringComparison.OrdinalIgnoreCase));
            if (show) { list.Add(r); _visible.Add(r); }
            else if (r.IsSelected) _hiddenSel++;
        }
        Items = new ObservableCollection<ResultItem>(list);
        if (SelectedItem is not null && !_visible.Contains(SelectedItem)) SelectedItem = null;
        UpdateSummary();
    }

    public void UpdateSummary()
    {
        string hidden = _hiddenSel > 0 ? $", {_hiddenSel:N0} hidden by filters" : "";
        Summary = $"{Items.Count:N0} shown of {_totalFiles:N0} files  ·  {_selCount:N0} selected ({Formatting.Bytes(_selBytes)}){hidden}";
        OnPropertyChanged(nameof(SelectedCount));
        OnPropertyChanged(nameof(SelectedBytes));
        OnPropertyChanged(nameof(HiddenSelectedCount));
    }

    /// <summary>Ticks every recoverable file in the current (filtered) list.</summary>
    public void SelectAllRecoverable()
    {
        _bulk = true;
        try { foreach (var i in Items) if (i.IsRecoverable) i.IsSelected = true; }
        finally { _bulk = false; }
        UpdateSummary();
    }

    /// <summary>Clears every tick, including files hidden by the current filters.</summary>
    public void SelectNone()
    {
        _bulk = true;
        try { foreach (var i in Session.Results) i.IsSelected = false; }
        finally { _bulk = false; }
        UpdateSummary();
    }

    /// <summary>Builds the folder tree from filesystem result paths.</summary>
    public void BuildFolders()
    {
        Folders.Clear();
        var root = new Dictionary<string, FolderNode>(StringComparer.OrdinalIgnoreCase);
        var top = new List<FolderNode>();
        foreach (var r in Session.Results)
        {
            if (r.Fs is null || r.IsDir) continue;
            string folder = r.Folder.Trim('\\');
            if (folder.Length == 0) continue;
            string acc = "";
            FolderNode? parent = null;
            foreach (var part in folder.Split('\\'))
            {
                acc = acc + "\\" + part;
                if (!root.TryGetValue(acc, out var node))
                {
                    node = new FolderNode { Name = part, FullPath = acc };
                    root[acc] = node;
                    if (parent is null) top.Add(node); else parent.Children.Add(node);
                }
                node.Count++;
                parent = node;
            }
        }
        foreach (var n in top.OrderBy(n => n.Name)) Folders.Add(n);
    }

    private async Task VerifySelectedAsync(CancellationToken ct)
    {
        if (Session.FsSession is not { } fs) return;
        var targets = Session.Results.Where(r => r.IsSelected && r.Fs is not null && !r.IsDir).ToList();
        if (targets.Count == 0) targets = Items.Where(r => r.Fs is not null && r.Deleted).Take(2000).ToList();
        int done = 0;
        foreach (var r in targets)
        {
            ct.ThrowIfCancellationRequested();
            var v = await Task.Run(() => fs.Verify(r.Fs!.Index, deep: true), ct);
            r.ApplyVerification(v);
            VerifyProgress = (double)++done / targets.Count;
        }
        if (HideUnrecoverable) Refresh();
    }

    private void RecoverSelected()
    {
        var sel = Session.Results.Where(r => r.IsSelected && !r.IsDir).ToList();
        if (sel.Count == 0 && SelectedItem is { IsDir: false } one) sel.Add(one);
        if (sel.Count == 0) { Error = "Select files to recover (tick the checkboxes)."; return; }
        var bad = sel.Where(r => !r.IsRecoverable).ToList();
        if (bad.Count > 0 && !Services.Dialogs.Confirm("Unrecoverable files selected",
                $"{bad.Count} selected file(s) were verified as not recoverable (zeroed by TRIM, overwritten or unsupported). They will be skipped. Continue?"))
            return;
        Error = "";
        Session.RequestQueue(sel);
    }
}
