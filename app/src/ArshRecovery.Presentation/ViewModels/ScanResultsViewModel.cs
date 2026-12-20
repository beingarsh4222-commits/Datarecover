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

    public ObservableCollection<ResultItem> Items { get; } = new();
    public ObservableCollection<FolderNode> Folders { get; } = new();

    private string _search = "";
    private string _category = Categories[0];
    private string _origin = Origins[0];
    private bool _deletedOnly = true, _hideUnrecoverable, _hideDuplicates = true;
    private FolderNode? _folder;
    private ResultItem? _selected;
    private string _summary = "";
    private bool _dirty;

    public string SearchText { get => _search; set { if (SetProperty(ref _search, value)) Refresh(); } }
    public string Category { get => _category; set { if (SetProperty(ref _category, value)) Refresh(); } }
    public string Origin { get => _origin; set { if (SetProperty(ref _origin, value)) Refresh(); } }
    public bool DeletedOnly { get => _deletedOnly; set { if (SetProperty(ref _deletedOnly, value)) Refresh(); } }
    public bool HideUnrecoverable { get => _hideUnrecoverable; set { if (SetProperty(ref _hideUnrecoverable, value)) Refresh(); } }
    public bool HideDuplicates { get => _hideDuplicates; set { if (SetProperty(ref _hideDuplicates, value)) Refresh(); } }
    public FolderNode? SelectedFolder { get => _folder; set { if (SetProperty(ref _folder, value)) Refresh(); } }
    public ResultItem? SelectedItem { get => _selected; set { if (SetProperty(ref _selected, value)) { Session.SelectedResult = value; PreviewCommand.Raise(); } } }
    public string Summary { get => _summary; set => SetProperty(ref _summary, value); }
    private double _verifyProgress;
    public double VerifyProgress { get => _verifyProgress; set => SetProperty(ref _verifyProgress, value); }

    public RelayCommand SelectAllCommand { get; }
    public RelayCommand SelectNoneCommand { get; }
    public AsyncCommand VerifySelectedCommand { get; }
    public RelayCommand RecoverSelectedCommand { get; }
    public RelayCommand PreviewCommand { get; }
    public RelayCommand ClearFolderCommand { get; }

    public ScanResultsViewModel(MainViewModel shell) : base(shell)
    {
        SelectAllCommand = new RelayCommand(() => { foreach (var i in Items) if (i.IsRecoverable) i.IsSelected = true; UpdateSummary(); });
        SelectNoneCommand = new RelayCommand(() => { foreach (var i in Session.Results) i.IsSelected = false; UpdateSummary(); });
        VerifySelectedCommand = new AsyncCommand(VerifySelectedAsync, () => Session.FsSession is not null, HandleError);
        RecoverSelectedCommand = new RelayCommand(RecoverSelected);
        PreviewCommand = new RelayCommand(() => Shell.Navigate("Preview"), () => SelectedItem is { IsDir: false });
        ClearFolderCommand = new RelayCommand(() => SelectedFolder = null);
        Session.Results.CollectionChanged += (_, e) => { _dirty = true; if (e.Action == NotifyCollectionChangedAction.Reset) Refresh(); };
    }

    public override void OnNavigatedTo()
    {
        if (_dirty) { BuildFolders(); Refresh(); }
        VerifySelectedCommand.Raise();
    }

    public void Refresh()
    {
        _dirty = false;
        Items.Clear();
        string prefix = SelectedFolder?.FullPath ?? "";
        foreach (var r in Session.Results)
        {
            if (r.IsDir) continue;
            if (DeletedOnly && !r.Deleted) continue;
            if (HideUnrecoverable && !r.IsRecoverable) continue;
            if (HideDuplicates && r.Duplicate) continue;
            if (Origin != Origins[0] && r.Origin != Origin) continue;
            if (Category != Categories[0] && r.Category != Category) continue;
            if (prefix.Length > 0 && !(r.Folder + "\\").StartsWith(prefix + "\\", StringComparison.OrdinalIgnoreCase)) continue;
            if (SearchText.Length > 0 && r.Name.IndexOf(SearchText, StringComparison.OrdinalIgnoreCase) < 0 &&
                r.Path.IndexOf(SearchText, StringComparison.OrdinalIgnoreCase) < 0) continue;
            Items.Add(r);
        }
        UpdateSummary();
    }

    public void UpdateSummary()
    {
        int sel = Session.Results.Count(r => r.IsSelected);
        ulong bytes = 0;
        foreach (var r in Session.Results) if (r.IsSelected) bytes += r.Size;
        Summary = $"{Items.Count:N0} shown of {Session.Results.Count(r => !r.IsDir):N0} files  ·  {sel:N0} selected ({Formatting.Bytes(bytes)})";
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
            r.Verification = v.Verification;
            r.Confidence = v.Confidence;
            if (!string.IsNullOrEmpty(v.Note)) r.Note = v.Note;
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
