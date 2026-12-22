using System.Collections.ObjectModel;
using ArshRecovery.Core;
using ArshRecovery.Core.Interop;
using ArshRecovery.Core.Services;
using ArshRecovery.Presentation.Mvvm;

namespace ArshRecovery.Presentation.ViewModels;

public sealed class JobRow : ObservableObject
{
    public JobRow(RecoveryJob job) { Job = job; }
    public RecoveryJob Job { get; }
    public string Name => Job.DisplayName;
    public string RelativePath => Job.RelativePath;
    public string SizeText => Formatting.Bytes(Job.Size);
    public string State => Job.State switch
    {
        JobState.DoneWithWarnings => "Done (warnings)",
        _ => Job.State.ToString(),
    };
    public double Progress => Job.Progress;
    public string Message => Job.Message;
    public string Output => Job.Result?.Path ?? "";
    public string Sha256 => Job.Result?.Sha256 ?? "";
    public bool IsFinished => Job.State is not (JobState.Queued or JobState.Running);
    public void Update()
    {
        OnPropertyChanged(nameof(State)); OnPropertyChanged(nameof(Progress)); OnPropertyChanged(nameof(Message));
        OnPropertyChanged(nameof(Output)); OnPropertyChanged(nameof(Sha256)); OnPropertyChanged(nameof(IsFinished));
    }
}

public sealed class RecoveryManagerViewModel : PageViewModel
{
    public override string Key => "Recovery";
    public override string Title => "Recovery Manager";
    public override string Icon => "\uE896";

    public ObservableCollection<JobRow> Jobs { get; } = new();
    private string _dest = "";
    private string _destMessage = "Choose a destination on a different physical disk.";
    private bool _destOk;
    private bool _keepStructure;
    private double _overall;
    private string _summary = "";
    private string? _report;

    public string Destination { get => _dest; set { if (SetProperty(ref _dest, value)) ValidateDestination(); } }
    public string DestinationMessage { get => _destMessage; set => SetProperty(ref _destMessage, value); }
    public bool DestinationOk { get => _destOk; set { if (SetProperty(ref _destOk, value)) StartCommand.Raise(); } }
    public bool KeepFolderStructure { get => _keepStructure; set => SetProperty(ref _keepStructure, value); }
    public double OverallProgress { get => _overall; set => SetProperty(ref _overall, value); }
    public string Summary { get => _summary; set => SetProperty(ref _summary, value); }
    public string? ReportPath { get => _report; set { SetProperty(ref _report, value); OpenReportFolderCommand.Raise(); } }
    public string TotalText => $"{Jobs.Count:N0} file(s), {Formatting.Bytes((ulong)Jobs.Sum(j => (decimal)j.Job.Size))}";

    public RelayCommand BrowseCommand { get; }
    public AsyncCommand StartCommand { get; }
    public RelayCommand CancelCommand { get; }
    public RelayCommand ClearCommand { get; }
    public RelayCommand OpenDestinationCommand { get; }
    public RelayCommand OpenReportFolderCommand { get; }
    public RelayCommand ExportReportCommand { get; }
    public RelayCommand PauseCommand { get; }
    private RecoveryQueue? _running;
    private bool _paused;
    public bool IsPaused { get => _paused; private set { if (SetProperty(ref _paused, value)) OnPropertyChanged(nameof(PauseText)); } }
    public string PauseText => IsPaused ? "Resume" : "Pause";

    public RecoveryManagerViewModel(MainViewModel shell) : base(shell)
    {
        _keepStructure = shell.Services.Settings.KeepFolderStructure;
        _dest = shell.Services.State.LastDestination is { Length: > 0 } d ? d : shell.Services.Settings.DefaultDestination;
        BrowseCommand = new RelayCommand(() =>
        {
            string? p = Services.Dialogs.PickFolder("Choose a recovery destination (must be on a different disk)", Destination);
            if (p is not null) Destination = p;
        });
        StartCommand = new AsyncCommand(RunAsync, () => DestinationOk && Jobs.Any(j => j.Job.State == JobState.Queued) && Session.HasSource, HandleError);
        ClearCommand = new RelayCommand(() => { Jobs.Clear(); Session.Queue.Clear(); Summary = ""; OnPropertyChanged(nameof(TotalText)); StartCommand.Raise(); },
            () => !StartCommand.IsRunning);
        StartCommand.PropertyChanged += (_, _) => ClearCommand.Raise();
        OpenDestinationCommand = new RelayCommand(() => Services.Shell.OpenFolder(Destination), () => Directory.Exists(Destination));
        OpenReportFolderCommand = new RelayCommand(() => Services.Shell.ShowInFolder(ReportPath!), () => ReportPath is not null);
        ExportReportCommand = new RelayCommand(ExportReport, () => Jobs.Any(j => j.IsFinished) && !StartCommand.IsRunning);
        StartCommand.PropertyChanged += (_, _) => ExportReportCommand.Raise();
        PauseCommand = new RelayCommand(() =>
        {
            if (_running is null) return;
            if (_running.IsPaused) _running.Resume(); else _running.Pause();
        }, () => StartCommand.IsRunning);
        StartCommand.PropertyChanged += (_, _) => PauseCommand.Raise();
        CancelCommand = new RelayCommand(() => { _running?.Resume(); StartCommand.Cancel(); }, () => StartCommand.IsRunning);
        StartCommand.PropertyChanged += (_, _) => CancelCommand.Raise();
    }

    public override void OnNavigatedTo() => ValidateDestination();

    public void Enqueue(IReadOnlyList<ResultItem> items)
    {
        var existing = new HashSet<string>(Jobs.Select(j => j.Job.FsItem is { } f ? $"fs:{f.Index}" : $"c:{j.Job.Carved!.Offset}"));
        foreach (var r in items)
        {
            string key = r.Fs is { } f ? $"fs:{f.Index}" : $"c:{r.Carved!.Offset}";
            if (!existing.Add(key)) continue;
            string rel = r.Fs is not null
                ? RecoveryQueue.BuildRelativePath(r.Fs.Path, KeepFolderStructure)
                : Path.Combine("Deep Scan", ResultItem.CategoryOf(r.Type), RecoveryQueue.CarvedFileName(r.Carved!));
            var job = new RecoveryJob
            {
                DisplayName = r.Name, RelativePath = rel, Size = r.Size, FsItem = r.Fs, Carved = r.Carved,
                PreVerification = r.Verification,
                PreStatus = r.RecoveryStatus,
            };
            Session.Queue.Add(job);
            Jobs.Add(new JobRow(job));
        }
        OnPropertyChanged(nameof(TotalText));
        ValidateDestination();
        StartCommand.Raise();
    }

    public void ValidateDestination()
    {
        ulong need = (ulong)Jobs.Where(j => j.Job.State == JobState.Queued).Sum(j => (decimal)j.Job.Size);
        var check = new DestinationValidator(Services.DriveProbe).Validate(Destination, Session.SourceMountPoints, Session.SourceIsImage ? Session.Source?.Path : null, need);
        if (check.IsOk && Session.Source is { } src)
        {
            try { src.CheckDestination(Destination); }
            catch (EngineException ex) { check = new DestinationCheck(DestinationStatus.SameDisk, ex.Message); }
        }
        DestinationOk = check.IsOk;
        DestinationMessage = check.Message;
        OpenDestinationCommand.Raise();
    }

    private async Task RunAsync(CancellationToken ct)
    {
        Error = "";
        ReportPath = null;
        ValidateDestination();
        if (!DestinationOk || Session.Source is not { } src) { Error = DestinationMessage; return; }
        Services.State.LastDestination = Destination;
        var pending = Jobs.Where(j => j.Job.State == JobState.Queued).Select(j => j.Job).ToList();
        var rows = Jobs.ToDictionary(j => j.Job);
        var queue = new RecoveryQueue(Services.History);
        _running = queue;
        queue.PausedChanged += paused => Services.Dispatcher.Post(() =>
        {
            IsPaused = paused;
            Summary = paused ? "Paused. The current file is held between blocks; press Resume to continue." : "Recovering...";
        });
        queue.JobChanged += job => Services.Dispatcher.Post(() => { if (rows.TryGetValue(job, out var r)) r.Update(); });
        var progress = new Progress<(RecoveryJob Job, double Overall)>(p =>
        {
            OverallProgress = p.Overall;
            if (rows.TryGetValue(p.Job, out var r)) r.Update();
        });
        Summary = $"Recovering {pending.Count} file(s)...";
        Services.Log.Info($"recovery started: {pending.Count} file(s) from {src.Path} to {Destination}");
        var result = await Task.Run(() => queue.Run(pending, src, Session.FsSession, Destination, progress, ct), CancellationToken.None);
        _running = null;
        IsPaused = false;
        OverallProgress = 1;
        foreach (var r in Jobs) r.Update();
        ReportPath = result.ReportPath;
        Summary = $"Recovered {result.Succeeded} verified, {result.Warnings} with warnings, {result.Failed} failed, {result.Skipped} skipped." +
                  (result.ReportPath is null ? "" : " A report was written next to the recovered files.");
        Session.Status = Summary;
        Services.Log.Info("recovery finished: " + Summary);
        foreach (var j in pending.Where(j => j.State is JobState.Failed))
            Services.Log.Warn($"recovery failed: {j.RelativePath}: {j.Message}");
        StartCommand.Raise();
        ExportReportCommand.Raise();
    }

    private void ExportReport()
    {
        string? path = Services.Dialogs.SaveReportFile("Export recovery report", $"arsh_recovery_report_{DateTime.Now:yyyyMMdd_HHmm}.pdf");
        if (path is null) return;
        try
        {
            var jobs = Jobs.Select(j => j.Job).ToList();
            ReportWriter.Write(ReportBuilders.Recovery(jobs, Session.SourceTitle, Destination), path);
            Summary += $" Report saved to {path}.";
            Services.Log.Info("recovery report exported: " + path);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { Error = "Could not save the report: " + ex.Message; }
    }
}
