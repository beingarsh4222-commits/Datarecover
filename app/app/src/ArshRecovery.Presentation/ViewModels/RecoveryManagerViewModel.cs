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
        CancelCommand = new RelayCommand(() => StartCommand.Cancel(), () => StartCommand.IsRunning);
        ClearCommand = new RelayCommand(() => { Jobs.Clear(); Session.Queue.Clear(); Summary = ""; OnPropertyChanged(nameof(TotalText)); StartCommand.Raise(); },
            () => !StartCommand.IsRunning);
        StartCommand.PropertyChanged += (_, _) => { CancelCommand.Raise(); ClearCommand.Raise(); };
        OpenDestinationCommand = new RelayCommand(() => Services.Shell.OpenFolder(Destination), () => Directory.Exists(Destination));
        OpenReportFolderCommand = new RelayCommand(() => Services.Shell.ShowInFolder(ReportPath!), () => ReportPath is not null);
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
        queue.JobChanged += job => Services.Dispatcher.Post(() => { if (rows.TryGetValue(job, out var r)) r.Update(); });
        var progress = new Progress<(RecoveryJob Job, double Overall)>(p =>
        {
            OverallProgress = p.Overall;
            if (rows.TryGetValue(p.Job, out var r)) r.Update();
        });
        Summary = $"Recovering {pending.Count} file(s)...";
        var result = await Task.Run(() => queue.Run(pending, src, Session.FsSession, Destination, progress, ct), CancellationToken.None);
        OverallProgress = 1;
        foreach (var r in Jobs) r.Update();
        ReportPath = result.ReportPath;
        Summary = $"Recovered {result.Succeeded} verified, {result.Warnings} with warnings, {result.Failed} failed, {result.Skipped} skipped." +
                  (result.ReportPath is null ? "" : " A report was written next to the recovered files.");
        Session.Status = Summary;
        StartCommand.Raise();
    }
}
