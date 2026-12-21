using System.Collections.ObjectModel;
using ArshRecovery.Core;
using ArshRecovery.Core.Interop;
using ArshRecovery.Core.Models;
using ArshRecovery.Presentation.Mvvm;

namespace ArshRecovery.Presentation.ViewModels;

public sealed class QuickScanViewModel : PageViewModel
{
    public override string Key => "QuickScan";
    public override string Title => "Quick Scan";
    public override string Icon => "\uE721";

    public ObservableCollection<PartitionInfo> Partitions { get; } = new();
    public ObservableCollection<string> Warnings { get; } = new();
    private PartitionInfo? _partition;
    public PartitionInfo? SelectedPartition { get => _partition; set { if (SetProperty(ref _partition, value)) { Session.SelectedPartition = value; StartCommand.Raise(); } } }
    private bool _deletedOnly = true;
    public bool DeletedOnly { get => _deletedOnly; set => SetProperty(ref _deletedOnly, value); }
    private double _progress;
    public double Progress { get => _progress; set => SetProperty(ref _progress, value); }
    private string _statusText = "Reads filesystem metadata (NTFS MFT, FAT32 / exFAT directories) to find deleted files with their original names and folders.";
    public string StatusText { get => _statusText; set => SetProperty(ref _statusText, value); }
    private long _found, _deleted;
    public long Found { get => _found; set => SetProperty(ref _found, value); }
    public long DeletedFound { get => _deleted; set => SetProperty(ref _deleted, value); }

    public AsyncCommand StartCommand { get; }
    public RelayCommand CancelCommand { get; }

    public QuickScanViewModel(MainViewModel shell) : base(shell)
    {
        StartCommand = new AsyncCommand(RunAsync, () => Session.HasSource && SelectedPartition is not null, HandleError);
        CancelCommand = new RelayCommand(() => StartCommand.Cancel(), () => StartCommand.IsRunning);
        StartCommand.PropertyChanged += (_, _) => CancelCommand.Raise();
        Session.SourceChanged += () => { _loadedFor = null; OnNavigatedTo(); };
    }

    private DiskSource? _loadedFor;

    public override void OnNavigatedTo()
    {
        // Rebuild the partition list only for a new source, and never while a
        // scan is running, so returning to this page keeps its state.
        if (!StartCommand.IsRunning && !ReferenceEquals(_loadedFor, Session.Source))
        {
            _loadedFor = Session.Source;
            Partitions.Clear();
            if (Session.Source is { } s)
                foreach (var p in s.Info.Partitions) Partitions.Add(p);
            SelectedPartition = Session.SelectedPartition ?? Partitions.FirstOrDefault();
        }
        StartCommand.Raise();
    }

    internal async Task RunAsync(CancellationToken ct)
    {
        Error = "";
        Warnings.Clear();
        if (Session.Source is not { } src || SelectedPartition is not { } part) return;
        if (part.Fs == "BitLocker") { Error = "This partition is BitLocker-encrypted. Unlock it in Windows and select the unlocked volume."; return; }
        Session.FsSession = null;
        foreach (var r in Session.Results.Where(r => r.Fs is not null).ToList()) Session.Results.Remove(r);
        Found = DeletedFound = 0;
        Progress = 0;
        StatusText = $"Scanning {part.Fs} partition #{part.Index}...";
        bool verify = Services.Settings.QuickVerifyDuringScan;
        bool deletedOnly = DeletedOnly && !Services.Settings.ShowLiveFiles;
        var buffer = new List<ResultItem>();
        var progress = new Progress<EngineProgress>(p => Progress = p.Fraction);
        void Flush()
        {
            List<ResultItem> batch;
            lock (buffer) { batch = new List<ResultItem>(buffer); buffer.Clear(); }
            if (batch.Count == 0) return;
            Services.Dispatcher.Post(() =>
            {
                foreach (var i in batch) Session.Results.Add(i);
                Found += batch.Count;
                DeletedFound += batch.Count(b => b.Deleted);
            });
        }
        var session = await Task.Run(() => src.QuickScan(part.Offset, part.Length, deletedOnly, verify, progress, item =>
        {
            lock (buffer) buffer.Add(new ResultItem(item));
            if (buffer.Count >= 500) Flush();
        }, ct), ct);
        Flush();
        Session.FsSession = session;
        foreach (var w in session.Summary.Warnings) Warnings.Add(w);
        Progress = 1;
        StatusText = $"{session.Summary.Fs} scan complete: {session.Summary.Entries:N0} entries, {session.Summary.Deleted:N0} deleted." +
                     (string.IsNullOrEmpty(session.Summary.Label) ? "" : $" Volume label \"{session.Summary.Label}\".");
        Session.Status = StatusText;
        // Show the results, unless the user has moved to another screen meanwhile.
        Services.Dispatcher.Post(() => { if (ReferenceEquals(Shell.CurrentPage, this)) Shell.Navigate("Results"); });
    }
}
