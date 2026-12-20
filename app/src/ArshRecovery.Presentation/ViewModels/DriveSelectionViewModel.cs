using System.Collections.ObjectModel;
using ArshRecovery.Core;
using ArshRecovery.Core.Interop;
using ArshRecovery.Core.Models;
using ArshRecovery.Presentation.Mvvm;

namespace ArshRecovery.Presentation.ViewModels;

public sealed class DiskRow(DiskInfo d)
{
    public DiskInfo Disk { get; } = d;
    public string Name => string.IsNullOrWhiteSpace(Disk.Model) ? "Unnamed disk" : Disk.Model;
    public string Path => Disk.Path;
    public string SizeText => Formatting.Bytes(Disk.Size);
    public string Bus => Disk.Bus;
    public string Kind => (Disk.Ssd ? "SSD" : "Disk") + (Disk.External ? " · External" : "") + (Disk.System ? " · System" : "");
    public string Volumes => string.Join("  ", Disk.Volumes.Select(v => string.IsNullOrEmpty(v.Mount) ? v.Fs : $"{v.Mount.TrimEnd('\\')} {v.Fs}".Trim()));
    public bool TrimWarning => Disk.Ssd || Disk.Trim;
}

public sealed class DriveSelectionViewModel : PageViewModel
{
    public override string Key => "Drives";
    public override string Title => "Drive Selection";
    public override string Icon => "\uEDA2";

    public ObservableCollection<DiskRow> Disks { get; } = new();
    private DiskRow? _selected;
    public DiskRow? SelectedDisk { get => _selected; set { if (SetProperty(ref _selected, value)) OpenDiskCommand.Raise(); } }
    private bool _showSystem;
    public bool ShowSystemDisks { get => _showSystem; set { if (SetProperty(ref _showSystem, value)) _ = RefreshCommand.ExecuteAsync(); } }
    public bool IsElevated => Services.Elevation.IsElevated;

    public AsyncCommand RefreshCommand { get; }
    public RelayCommand OpenDiskCommand { get; }
    public RelayCommand OpenImageCommand { get; }
    public RelayCommand ElevateCommand { get; }
    public RelayCommand CloseSourceCommand { get; }

    public DriveSelectionViewModel(MainViewModel shell) : base(shell)
    {
        RefreshCommand = new AsyncCommand(RefreshAsync, onError: HandleError);
        OpenDiskCommand = new RelayCommand(OpenSelectedDisk, () => SelectedDisk is not null);
        OpenImageCommand = new RelayCommand(OpenImage);
        ElevateCommand = new RelayCommand(() => Services.Elevation.RestartElevated(), () => !IsElevated);
        CloseSourceCommand = new RelayCommand(() => { Session.Close(); Shell.Imaging.Reset(); }, () => Session.HasSource);
        Session.SourceChanged += () => CloseSourceCommand.Raise();
    }

    public override void OnNavigatedTo() => _ = RefreshCommand.ExecuteAsync();

    private async Task RefreshAsync(CancellationToken ct)
    {
        Error = "";
        var disks = await Task.Run(RecoveryEngine.ListDisks, ct);
        string? keep = SelectedDisk?.Path;
        Disks.Clear();
        foreach (var d in disks.Where(d => ShowSystemDisks || !d.System).OrderByDescending(d => d.External)) Disks.Add(new DiskRow(d));
        SelectedDisk = Disks.FirstOrDefault(d => d.Path == keep);
        if (Disks.Count == 0) Error = ShowSystemDisks ? "No disks were found." : "No external or secondary disks found. Connect the drive, or enable \"Show system disk\".";
    }

    /// <summary>Called when Windows reports a device arrival/removal.</summary>
    public void OnDevicesChanged()
    {
        _ = RefreshCommand.ExecuteAsync();
        if (Session.Disk is { } d && Session.HasSource)
        {
            try
            {
                if (!RecoveryEngine.ListDisks().Any(x => x.Path == d.Path && x.Serial == d.Serial))
                {
                    Session.SourceLost = true;
                    Session.Status = "Source disk disconnected. Running operations will stop; reconnect to resume.";
                }
            }
            catch (EngineException) { }
        }
    }

    private void OpenSelectedDisk()
    {
        if (SelectedDisk is null) return;
        Error = "";
        var d = SelectedDisk.Disk;
        if (!Services.Dialogs.AskDiskAccessConsent($"{SelectedDisk.Name} ({d.Path}, {Formatting.Bytes(d.Size)})", d.System)) return;
        if (!Services.Elevation.IsElevated)
        {
            if (Services.Dialogs.Confirm("Administrator rights required",
                    "Reading a physical disk requires administrator rights. Restart ARSH SSD Recovery Pro as administrator now?"))
                Services.Elevation.RestartElevated();
            return;
        }
        try
        {
            Session.OpenSource(d.Path, d, consent: true);
            Services.State.LastSourcePath = d.Path;
            Shell.Navigate("DiskInfo");
        }
        catch (EngineException ex) { HandleError(ex); }
    }

    private void OpenImage()
    {
        string? path = Services.Dialogs.OpenImageFile();
        if (path is null) return;
        Error = "";
        try
        {
            // An image file is read-only input; it is not a raw device.
            Session.OpenSource(path, null, consent: false);
            Services.State.LastSourcePath = path;
            Shell.Navigate("DiskInfo");
        }
        catch (EngineException ex) { HandleError(ex); }
    }
}
