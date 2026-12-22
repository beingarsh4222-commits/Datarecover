using ArshRecovery.Core.Models;
using System.Collections.ObjectModel;
using System.Collections.Specialized;
using ArshRecovery.Core;
using ArshRecovery.Core.Interop;
using ArshRecovery.Core.Services;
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
    public static readonly string[] SizeFilters = ["Any size", "Under 100 KB", "100 KB - 10 MB", "10 MB - 1 GB", "Over 1 GB", "Empty (0 bytes)"];
    public static readonly string[] DateFilters = ["Any date", "Last 7 days", "Last 30 days", "Last 12 months", "Older than 1 year", "Unknown date"];

    public static bool SizeMatches(string filter, ulong size) => filter switch
    {
        "Under 100 KB" => size < 100UL << 10,
        "100 KB - 10 MB" => size >= 100UL << 10 && size < 10UL << 20,
        "10 MB - 1 GB" => size >= 10UL << 20 && size < 1UL << 30,
        "Over 1 GB" => size >= 1UL << 30,
        "Empty (0 bytes)" => size == 0,
        _ => true,
    };

    /// <summary>Date filter on the file's last-modified time (filesystem results only; carved files have no date).</summary>
    public static bool DateMatches(string filter, long unixSeconds, DateTimeOffset now)
    {
        if (filter == DateFilters[0]) return true;
        if (unixSeconds <= 0) return filter == "Unknown date";
        var t = DateTimeOffset.FromUnixTimeSeconds(unixSeconds);
        return filter switch
        {
            "Last 7 days" => t >= now.AddDays(-7),
            "Last 30 days" => t >= now.AddDays(-30),
            "Last 12 months" => t >= now.AddYears(-1),
            "Older than 1 year" => t < now.AddYears(-1),
            _ => false,
        };
    }

    /// <summary>Search: plain text matches name or path; ".ext" or "*.ext" matches the extension; "folder\" text matches the folder path.</summary>
    public static bool SearchMatches(string search, ResultItem r)
    {
        if (search.Length == 0) return true;
        string s = search.Trim();
        if (s.StartsWith("*.", StringComparison.Ordinal)) s = s[1..];
        if (s.StartsWith('.') && s.Length > 1 && s.IndexOfAny(['\\', '/', ' ']) < 0)
            return r.Name.EndsWith(s, StringComparison.OrdinalIgnoreCase);
        return r.Name.Contains(s, StringComparison.OrdinalIgnoreCase) || r.Path.Contains(s, StringComparison.OrdinalIgnoreCase);
    }

    private ObservableCollection<ResultItem> _items = new();
    /// <summary>Filtered view. Replaced as a whole on refresh (one UI notification, fast for large lists).</summary>
    public ObservableCollection<ResultItem> Items { get => _items; private set => SetProperty(ref _items, value); }
    public ObservableCollection<FolderNode> Folders { get; } = new();

    private string _search = "";
    private string _category = Categories[0];
    private string _origin = Origins[0];
    private string _statusFilter = AllStatuses;
    private string _sizeFilter = SizeFilters[0];
    private string _dateFilter = DateFilters[0];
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
    public string SizeFilter { get => _sizeFilter; set { if (SetProperty(ref _sizeFilter, value ?? SizeFilters[0])) Refresh(); } }
    public string DateFilter { get => _dateFilter; set { if (SetProperty(ref _dateFilter, value ?? DateFilters[0])) Refresh(); } }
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
    public RelayCommand ExportReportCommand { get; }
    public RelayCommand ResetFiltersCommand { get; }

    public ScanResultsViewModel(MainViewModel shell) : base(shell)
    {
        SelectAllCommand = new RelayCommand(SelectAllRecoverable);
        SelectNoneCommand = new RelayCommand(SelectNone);
        VerifySelectedCommand = new AsyncCommand(VerifySelectedAsync, () => Session.FsSession is not null, HandleError);
        RecoverSelectedCommand = new RelayCommand(RecoverSelected);
        PreviewCommand = new RelayCommand(() => Shell.Navigate("Preview"), () => SelectedItem is { IsDir: false });
        ClearFolderCommand = new RelayCommand(() => SelectedFolder = null);
        ToggleItemCommand = new RelayCommand(p => (p as ResultItem ?? SelectedItem)?.Toggle());
        ExportReportCommand = new RelayCommand(ExportReport, () => Items.Count > 0);
        ResetFiltersCommand = new RelayCommand(ResetFilters);
        LoadFilters();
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
                && SizeMatches(SizeFilter, r.Size)
                && DateMatches(DateFilter, r.Fs?.Modified ?? 0, DateTimeOffset.Now)
                && !(HideUnrecoverable && !r.IsRecoverable)
                && !(HideDuplicates && r.Duplicate)
                && (Origin == Origins[0] || r.Origin == Origin)
                && (Category == Categories[0] || r.Category == Category)
                && (StatusFilter == AllStatuses || r.RecoveryStatusText == StatusFilter)
                && (prefix.Length == 0 || (r.Folder + "\\").StartsWith(prefix + "\\", StringComparison.OrdinalIgnoreCase))
                && SearchMatches(SearchText, r);
            if (show) { list.Add(r); _visible.Add(r); }
            else if (r.IsSelected) _hiddenSel++;
        }
        Items = new ObservableCollection<ResultItem>(list);
        ExportReportCommand?.Raise();
        SaveFilters();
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

    // ---------------------------------------------------------------- filters persistence

    private bool _loadingFilters;

    private void LoadFilters()
    {
        var f = Services.State.ResultFilters;
        _loadingFilters = true;
        try
        {
            _search = f.SearchText ?? "";
            _category = Categories.Contains(f.Category) ? f.Category : Categories[0];
            _origin = Origins.Contains(f.Origin) ? f.Origin : Origins[0];
            _statusFilter = StatusFilters.Contains(f.Status) ? f.Status : AllStatuses;
            _sizeFilter = SizeFilters.Contains(f.Size) ? f.Size : SizeFilters[0];
            _dateFilter = DateFilters.Contains(f.Date) ? f.Date : DateFilters[0];
            _deletedOnly = f.DeletedOnly;
            _hideUnrecoverable = f.HideUnrecoverable;
            _hideDuplicates = f.HideDuplicates;
        }
        finally { _loadingFilters = false; }
    }

    private void SaveFilters()
    {
        if (_loadingFilters) return;
        var f = Services.State.ResultFilters;
        f.SearchText = _search; f.Category = _category; f.Origin = _origin; f.Status = _statusFilter;
        f.Size = _sizeFilter; f.Date = _dateFilter; f.DeletedOnly = _deletedOnly;
        f.HideUnrecoverable = _hideUnrecoverable; f.HideDuplicates = _hideDuplicates;
    }

    public void ResetFilters()
    {
        _loadingFilters = true;
        try
        {
            SearchText = ""; Category = Categories[0]; Origin = Origins[0]; StatusFilter = AllStatuses;
            SizeFilter = SizeFilters[0]; DateFilter = DateFilters[0]; DeletedOnly = false; HideUnrecoverable = false;
            HideDuplicates = false; SelectedFolder = null;
        }
        finally { _loadingFilters = false; }
        Refresh();
    }

    public string FilterDescription
    {
        get
        {
            var parts = new List<string>();
            if (_search.Length > 0) parts.Add($"search \"{_search}\"");
            if (_category != Categories[0]) parts.Add(_category);
            if (_origin != Origins[0]) parts.Add(_origin);
            if (_statusFilter != AllStatuses) parts.Add("status " + _statusFilter);
            if (_sizeFilter != SizeFilters[0]) parts.Add(_sizeFilter);
            if (_dateFilter != DateFilters[0]) parts.Add(_dateFilter);
            if (_deletedOnly) parts.Add("deleted only");
            if (_hideUnrecoverable) parts.Add("recoverable only");
            if (_hideDuplicates) parts.Add("no duplicates");
            if (_folder is not null) parts.Add("folder " + _folder.FullPath);
            return parts.Count == 0 ? "none (all files)" : string.Join(", ", parts);
        }
    }

    private void ExportReport()
    {
        string? path = Services.Dialogs.SaveReportFile("Export scan report", $"arsh_scan_report_{DateTime.Now:yyyyMMdd_HHmm}.pdf");
        if (path is null) return;
        try
        {
            var table = ReportBuilders.Scan(Items.ToList(), Session.SourceTitle, FilterDescription);
            ReportWriter.Write(table, path);
            Session.Status = $"Scan report with {Items.Count:N0} file(s) saved to {path}";
            Services.Log.Info($"scan report exported ({Items.Count} files): {path}");
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { Error = "Could not save the report: " + ex.Message; }
    }
}
