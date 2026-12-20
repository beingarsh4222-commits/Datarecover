using ArshRecovery.Core;
using ArshRecovery.Core.Interop;
using ArshRecovery.Core.Models;
using ArshRecovery.Core.Services;
using ArshRecovery.Presentation.Mvvm;

namespace ArshRecovery.Presentation.ViewModels;

public sealed class DiskImagingViewModel : PageViewModel
{
    public override string Key => "Imaging";
    public override string Title => "Disk Imaging";
    public override string Icon => "\uE8F1";

    private string _imagePath = "";
    private uint _blockKb;
    private uint _retries;
    private double _progress;
    private string _statusText = "Create a sector-by-sector image, then recover from the image instead of the original disk.";
    private string _speed = "", _eta = "", _badText = "";
    private ImageResult? _last;

    public string ImagePath { get => _imagePath; set { if (SetProperty(ref _imagePath, value)) StartCommand.Raise(); } }
    public uint BlockSizeKb { get => _blockKb; set => SetProperty(ref _blockKb, Math.Clamp(value, 4u, 65536u)); }
    public uint Retries { get => _retries; set => SetProperty(ref _retries, Math.Min(value, 16u)); }
    public double Progress { get => _progress; set => SetProperty(ref _progress, value); }
    public string StatusText { get => _statusText; set => SetProperty(ref _statusText, value); }
    public string Speed { get => _speed; set => SetProperty(ref _speed, value); }
    public string Eta { get => _eta; set => SetProperty(ref _eta, value); }
    public string BadSectorText { get => _badText; set => SetProperty(ref _badText, value); }
    public ImageResult? LastResult { get => _last; set { SetProperty(ref _last, value); VerifyCommand.Raise(); OpenImageCommand.Raise(); } }
    public bool CanResume => LastResult is { Status: "paused" or "device_removed" };

    public AsyncCommand StartCommand { get; }
    public RelayCommand PauseCommand { get; }
    public RelayCommand BrowseCommand { get; }
    public AsyncCommand VerifyCommand { get; }
    public RelayCommand OpenImageCommand { get; }

    public DiskImagingViewModel(MainViewModel shell) : base(shell)
    {
        _blockKb = shell.Services.Settings.ImageBlockSizeKb;
        _retries = shell.Services.Settings.ImageRetries;
        StartCommand = new AsyncCommand(RunAsync, () => Session.HasSource && !string.IsNullOrWhiteSpace(ImagePath), HandleError);
        PauseCommand = new RelayCommand(() => StartCommand.Cancel(), () => StartCommand.IsRunning);
        StartCommand.PropertyChanged += (_, _) => PauseCommand.Raise();
        BrowseCommand = new RelayCommand(Browse);
        VerifyCommand = new AsyncCommand(VerifyAsync, () => LastResult is { Status: "completed" }, HandleError);
        OpenImageCommand = new RelayCommand(OpenImageAsSource, () => LastResult is { Status: "completed" });
        Session.SourceChanged += () => StartCommand.Raise();
    }

    public void Reset()
    {
        LastResult = null;
        Progress = 0;
        Speed = Eta = BadSectorText = "";
    }

    private void Browse()
    {
        string name = $"{RecoveryQueue.SanitizeComponent(Session.SourceTitle)}_{DateTime.Now:yyyyMMdd_HHmm}.img";
        string? p = Services.Dialogs.SaveImageFile(name, Services.State.LastDestination);
        if (p is not null) ImagePath = p;
    }

    private async Task RunAsync(CancellationToken ct)
    {
        Error = "";
        if (Session.Source is not { } src) return;
        string dir = Path.GetDirectoryName(Path.GetFullPath(ImagePath)) ?? "";
        var check = new DestinationValidator(Services.DriveProbe).Validate(dir, Session.SourceMountPoints, null, CanResume ? 0 : src.Info.Size);
        if (!check.IsOk) { Error = check.Message; return; }
        var opt = new ImageOptions { BlockSize = BlockSizeKb * 1024, Retries = Retries, Resume = true };
        var meter = new RateMeter(LastResult?.BytesDone ?? 0);
        StatusText = CanResume ? "Resuming image..." : "Imaging...";
        var progress = new Progress<EngineProgress>(p =>
        {
            Progress = p.Fraction;
            (Speed, Eta) = meter.Describe(p.Done, p.Total);
            StatusText = $"Imaging: {Formatting.Bytes(p.Done)} of {Formatting.Bytes(p.Total)}";
        });
        var r = await Task.Run(() => src.CreateImage(ImagePath, opt, progress, ct), CancellationToken.None);
        LastResult = r;
        OnPropertyChanged(nameof(CanResume));
        BadSectorText = r.BadBytes == 0 ? "No unreadable sectors" : $"{Formatting.Bytes(r.BadBytes)} unreadable in {r.BadRanges.Count} range(s); zero-filled and logged";
        StatusText = r.Status switch
        {
            "completed" => $"Image complete. SHA-256: {r.Sha256}",
            "paused" => $"Paused at {Formatting.Bytes(r.BytesDone)}. Press Start to resume.",
            "device_removed" => "Source disconnected. Reconnect it, select it again and press Start to resume.",
            _ => "Imaging failed: " + r.Error,
        };
        if (r.Status == "device_removed") Session.SourceLost = true;
        if (r.Status == "failed") Error = r.Error;
        if (r.Status == "completed") Services.State.LastDestination = dir;
    }

    private async Task VerifyAsync(CancellationToken ct)
    {
        Error = "";
        StatusText = "Verifying image hash...";
        var progress = new Progress<EngineProgress>(p => Progress = p.Fraction);
        var v = await Task.Run(() => RecoveryEngine.VerifyImage(ImagePath, progress, ct), CancellationToken.None);
        StatusText = v.Ok ? $"Image verified: SHA-256 matches ({v.Computed})" : $"Verification FAILED: {v.Error}";
        if (!v.Ok) Error = v.Error;
    }

    private void OpenImageAsSource()
    {
        try
        {
            Session.OpenSource(ImagePath, null, consent: false);
            Shell.Navigate("DiskInfo");
        }
        catch (EngineException ex) { HandleError(ex); }
    }
}
