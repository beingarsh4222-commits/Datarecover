using System.Collections.ObjectModel;
using ArshRecovery.Core;
using ArshRecovery.Core.Data;
using ArshRecovery.Core.Interop;
using ArshRecovery.Core.Models;
using ArshRecovery.Presentation.Mvvm;

namespace ArshRecovery.Presentation.ViewModels;

public sealed class FileTypeOption(string ext, string label, bool on) : ObservableObject
{
    private bool _on = on;
    public string Ext { get; } = ext;
    public string Label { get; } = label;
    public bool IsChecked { get => _on; set => SetProperty(ref _on, value); }
}

public sealed class DeepScanViewModel : PageViewModel
{
    public override string Key => "DeepScan";
    public override string Title => "Deep Scan";
    public override string Icon => "\uE9D9";

    public static readonly (string Ext, string Label)[] AllTypes =
    [
        ("jpg", "JPG / JPEG"), ("png", "PNG"), ("gif", "GIF"), ("bmp", "BMP"), ("tif", "TIFF"), ("pdf", "PDF"),
        ("doc", "DOC (Word 97-2003)"), ("docx", "DOCX"), ("xlsx", "XLSX"), ("pptx", "PPTX"), ("txt", "TXT (low confidence)"),
        ("mp4", "MP4"), ("mov", "MOV"), ("avi", "AVI"), ("mkv", "MKV"), ("mp3", "MP3"), ("wav", "WAV"),
        ("zip", "ZIP"), ("rar", "RAR"), ("7z", "7Z"),
    ];

    public ObservableCollection<FileTypeOption> FileTypes { get; } = new();
    public ObservableCollection<DeepScanSession> ResumableSessions { get; } = new();
    public ObservableCollection<PartitionInfo> Ranges { get; } = new();
    private PartitionInfo? _range;
    public PartitionInfo? SelectedRange { get => _range; set => SetProperty(ref _range, value); }
    private DeepScanSession? _resume;
    public DeepScanSession? SelectedSession { get => _resume; set { if (SetProperty(ref _resume, value)) { ResumeCommand.Raise(); DiscardCommand.Raise(); } } }

    private double _progress;
    public double Progress { get => _progress; set => SetProperty(ref _progress, value); }
    private string _status = "Searches every sector for file signatures. Finds files even when the filesystem is damaged or formatted, but original names and folders are lost.";
    public string StatusText { get => _status; set => SetProperty(ref _status, value); }
    private string _speed = "", _eta = "";
    public string Speed { get => _speed; set => SetProperty(ref _speed, value); }
    public string Eta { get => _eta; set => SetProperty(ref _eta, value); }
    private long _found;
    public long Found { get => _found; set => SetProperty(ref _found, value); }
    private ulong _unreadable;
    public ulong UnreadableSectors { get => _unreadable; set => SetProperty(ref _unreadable, value); }
    public ObservableCollection<InfoRow> FoundByType { get; } = new();

    public AsyncCommand StartCommand { get; }
    public AsyncCommand ResumeCommand { get; }
    public RelayCommand PauseCommand { get; }
    public RelayCommand DiscardCommand { get; }

    private DeepScanSession? _active;
    private readonly Dictionary<string, int> _counts = new();

    public DeepScanViewModel(MainViewModel shell) : base(shell)
    {
        var enabled = new HashSet<string>(shell.Services.Settings.DeepScanTypes);
        foreach (var (e, l) in AllTypes) FileTypes.Add(new FileTypeOption(e, l, enabled.Contains(e) || (e == "txt" && shell.Services.Settings.DeepScanIncludeText)));
        StartCommand = new AsyncCommand(ct => RunAsync(null, ct), () => Session.HasSource && !ResumeCommand!.IsRunning, HandleError);
        ResumeCommand = new AsyncCommand(ct => RunAsync(SelectedSession, ct), CanResume, HandleError);
        PauseCommand = new RelayCommand(() => { StartCommand.Cancel(); ResumeCommand.Cancel(); }, () => StartCommand.IsRunning || ResumeCommand.IsRunning);
        DiscardCommand = new RelayCommand(Discard, () => SelectedSession is not null && !StartCommand.IsRunning && !ResumeCommand.IsRunning);
        StartCommand.PropertyChanged += (_, _) => { PauseCommand.Raise(); ResumeCommand.Raise(); DiscardCommand.Raise(); };
        ResumeCommand.PropertyChanged += (_, _) => { PauseCommand.Raise(); StartCommand.Raise(); DiscardCommand.Raise(); };
        Session.SourceChanged += () => { _rangesFor = null; OnNavigatedTo(); };
    }

    private bool CanResume() =>
        SelectedSession is not null && Session.Source is { } s && !StartCommand.IsRunning &&
        string.Equals(s.Path, SelectedSession.SourcePath, StringComparison.OrdinalIgnoreCase);

    private DiskSource? _rangesFor;
    private bool IsScanning => StartCommand.IsRunning || ResumeCommand.IsRunning;

    public override void OnNavigatedTo()
    {
        if (IsScanning) { StartCommand.Raise(); ResumeCommand.Raise(); return; } // never disturb a running scan
        if (!ReferenceEquals(_rangesFor, Session.Source))
        {
            // New source: rebuild the range list. Same source: keep the user's choice.
            _rangesFor = Session.Source;
            Ranges.Clear();
            if (Session.Source is { } src)
            {
                Ranges.Add(new PartitionInfo { Index = 0, Scheme = "Whole source", Fs = "Entire disk", Offset = 0, Length = src.Info.Size });
                foreach (var p in src.Info.Partitions) Ranges.Add(p);
                SelectedRange = Ranges[0];
            }
        }
        RefreshSessions();
    }

    /// <summary>Reloads the saved-scan list, keeping the selected session when it still exists.</summary>
    private void RefreshSessions()
    {
        long keepId = SelectedSession?.Id ?? 0;
        ResumableSessions.Clear();
        foreach (var s in Services.DeepScans.Resumable()) ResumableSessions.Add(s);
        SelectedSession = ResumableSessions.FirstOrDefault(s => s.Id == keepId)
            ?? ResumableSessions.FirstOrDefault(s => Session.Source is { } src2 && string.Equals(src2.Path, s.SourcePath, StringComparison.OrdinalIgnoreCase));
        StartCommand.Raise(); ResumeCommand.Raise();
    }

    private void Discard()
    {
        if (SelectedSession is null) return;
        if (!Services.Dialogs.Confirm("Discard scan", "Delete the saved progress and results of this deep scan?")) return;
        Services.DeepScans.Delete(SelectedSession.Id);
        ResumableSessions.Remove(SelectedSession);
        SelectedSession = null;
    }

    internal async Task RunAsync(DeepScanSession? resume, CancellationToken ct)
    {
        Error = "";
        if (Session.Source is not { } src) { Error = "Select a source first."; return; }
        var types = FileTypes.Where(t => t.IsChecked).Select(t => t.Ext).ToList();
        if (types.Count == 0) { Error = "Select at least one file type."; return; }
        bool text = types.Remove("txt");

        // Remove previous carved results from the list.
        foreach (var r in Session.Results.Where(r => r.Carved is not null).ToList()) Session.Results.Remove(r);
        _counts.Clear();
        FoundByType.Clear();
        Found = 0;
        UnreadableSectors = 0;

        if (resume is null)
        {
            var range = SelectedRange ?? new PartitionInfo { Offset = 0, Length = src.Info.Size };
            _active = Services.DeepScans.Create(src.Path, range.Offset, range.Offset + range.Length, string.Join(",", types), text);
        }
        else
        {
            _active = resume;
            types = resume.Types.Split(',', StringSplitOptions.RemoveEmptyEntries).ToList();
            text = resume.IncludeText;
            var previous = Services.DeepScans.Items(resume.Id);
            foreach (var c in previous) AddFound(c);
        }
        var active = _active;
        Services.State.LastDeepScanSessionId = active.Id;
        Services.DeepScans.Checkpoint(active.Id, active.NextOffset, "running");

        var opt = new DeepScanOptions
        {
            Start = active.NextOffset, End = active.RangeEnd, Types = types, IncludeText = text,
            Alignment = Services.Settings.DeepScanAlignment,
        };
        var meter = new RateMeter(active.NextOffset);
        long lastCheckpoint = Environment.TickCount64;
        ulong lastOffset = active.NextOffset;
        ulong span = Math.Max(1, active.RangeEnd - active.RangeStart);
        var progress = new Progress<EngineProgress>(p =>
        {
            Progress = (double)(p.Done - active.RangeStart) / span;
            (Speed, Eta) = meter.Describe(p.Done, p.Total);
            StatusText = $"Scanning: {Formatting.Bytes(p.Done - active.RangeStart)} of {Formatting.Bytes(span)}";
        });
        StatusText = resume is null ? "Deep scan started..." : $"Resuming at {Formatting.Bytes(active.NextOffset)}...";

        CarveSummary summary;
        try
        {
            summary = await Task.Run(() => src.DeepScan(opt, new ProgressRelay(progress, (done) =>
            {
                lastOffset = done;
                // Every item before `done` has been persisted (items are stored
                // synchronously in the callback), so it is a safe resume point.
                if (Environment.TickCount64 - lastCheckpoint > 3000)
                {
                    Services.DeepScans.Checkpoint(active.Id, done, "running");
                    lastCheckpoint = Environment.TickCount64;
                }
            }), c =>
            {
                Services.DeepScans.AddItem(active.Id, c);
                Services.Dispatcher.Post(() => AddFound(c));
            }, ct), CancellationToken.None);
        }
        catch (DeviceRemovedException)
        {
            Services.DeepScans.Checkpoint(active.Id, lastOffset, "interrupted");
            throw;
        }
        UnreadableSectors = summary.UnreadableSectors;
        if (summary.Cancelled)
        {
            Services.DeepScans.Checkpoint(active.Id, summary.NextOffset, "paused");
            StatusText = $"Paused at {Formatting.Bytes(summary.NextOffset)}. {Found:N0} files found so far. Select the session and press Resume to continue.";
            Services.Log.Info("deep scan: " + StatusText);
        }
        else
        {
            Services.DeepScans.Checkpoint(active.Id, summary.NextOffset, "completed");
            Progress = 1;
            StatusText = $"Deep scan complete: {Found:N0} files found" + (summary.UnreadableSectors > 0 ? $", {summary.UnreadableSectors:N0} unreadable sectors skipped." : ".");
            Services.Log.Info("deep scan: " + StatusText);
        }
        Session.Status = StatusText;
        RefreshSessions();
    }

    private void AddFound(CarvedItem c)
    {
        Session.Results.Add(new ResultItem(c));
        Found++;
        _counts[c.Type] = _counts.GetValueOrDefault(c.Type) + 1;
        FoundByType.Clear();
        foreach (var kv in _counts.OrderByDescending(k => k.Value)) FoundByType.Add(new InfoRow(kv.Key.ToUpperInvariant(), kv.Value.ToString("N0")));
    }

    /// <summary>Forwards progress to the UI and to a synchronous checkpoint hook.</summary>
    private sealed class ProgressRelay(IProgress<EngineProgress> ui, Action<ulong> hook) : IProgress<EngineProgress>
    {
        public void Report(EngineProgress value) { hook(value.Done); ui.Report(value); }
    }
}
