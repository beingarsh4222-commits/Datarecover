using System.Collections.ObjectModel;
using ArshRecovery.Core;
using ArshRecovery.Core.Data;
using ArshRecovery.Core.Interop;
using ArshRecovery.Core.Services;
using ArshRecovery.Presentation.Mvvm;

namespace ArshRecovery.Presentation.ViewModels;

public sealed class RecoveryHistoryViewModel : PageViewModel
{
    public override string Key => "History";
    public override string Title => "Recovery History";
    public override string Icon => "\uE81C";

    public ObservableCollection<HistoryEntry> Entries { get; } = new();
    private string _search = "";
    public string SearchText { get => _search; set { if (SetProperty(ref _search, value)) Load(); } }
    private HistoryEntry? _selected;
    public HistoryEntry? Selected { get => _selected; set { if (SetProperty(ref _selected, value)) { RevalidateCommand.Raise(); ShowCommand.Raise(); } } }
    private string _message = "";
    public string Message { get => _message; set => SetProperty(ref _message, value); }

    public RelayCommand RefreshCommand { get; }
    public RelayCommand ExportCommand { get; }
    public RelayCommand ClearCommand { get; }
    public RelayCommand RevalidateCommand { get; }
    public RelayCommand ShowCommand { get; }

    public RecoveryHistoryViewModel(MainViewModel shell) : base(shell)
    {
        RefreshCommand = new RelayCommand(Load);
        ExportCommand = new RelayCommand(Export, () => Entries.Count > 0);
        ClearCommand = new RelayCommand(() =>
        {
            if (!Services.Dialogs.Confirm("Clear history", "Remove all recovery history entries? Recovered files are not affected.")) return;
            Services.History.Clear();
            Load();
        }, () => Entries.Count > 0);
        RevalidateCommand = new RelayCommand(Revalidate, () => Selected is { Success: true });
        ShowCommand = new RelayCommand(() => Services.Shell.ShowInFolder(Selected!.OutputPath), () => Selected is { OutputPath.Length: > 0 });
    }

    public override void OnNavigatedTo() => Load();

    public void Load()
    {
        Entries.Clear();
        foreach (var e in Services.History.List(5000, SearchText)) Entries.Add(e);
        ExportCommand.Raise(); ClearCommand.Raise();
        Message = $"{Entries.Count:N0} entries";
    }

    private void Export()
    {
        string? path = Services.Dialogs.SaveReportFile("Export recovery history", $"arsh_recovery_history_{DateTime.Now:yyyyMMdd}.pdf");
        if (path is null) return;
        try
        {
            if (Path.GetExtension(path).Equals(".pdf", StringComparison.OrdinalIgnoreCase))
                ReportWriter.WritePdf(ReportBuilders.History(Entries.ToList()), path);
            else
            {
                using var fs = new FileStream(path, FileMode.Create, FileAccess.Write); // user explicitly chose this file in a Save dialog
                using var w = new StreamWriter(fs, new System.Text.UTF8Encoding(true));
                w.Write(HistoryRepository.ToCsv(Entries));
            }
            Message = $"Exported {Entries.Count:N0} entries to {path}";
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { Error = ex.Message; }
    }

    /// <summary>Re-checks a recovered file (e.g. after copying it elsewhere).</summary>
    private void Revalidate()
    {
        if (Selected is not { } e) return;
        if (!File.Exists(e.OutputPath)) { Message = "The recovered file no longer exists at its original location."; return; }
        try
        {
            var v = RecoveryEngine.ValidateFile(e.OutputPath);
            Message = $"{Path.GetFileName(e.OutputPath)}: {Formatting.VerificationText(v.Verification)}" + (string.IsNullOrEmpty(v.Note) ? "" : $" ({v.Note})");
        }
        catch (EngineException ex) { Error = ex.Message; }
    }
}

public sealed class SettingsViewModel : PageViewModel
{
    public override string Key => "Settings";
    public override string Title => "Settings";
    public override string Icon => "\uE713";

    private AppSettings _s;
    public SettingsViewModel(MainViewModel shell) : base(shell)
    {
        _s = Clone(shell.Services.Settings);
        SaveCommand = new RelayCommand(Save);
        ResetCommand = new RelayCommand(() => { _s = new AppSettings(); OnPropertyChanged(string.Empty); });
        BrowseCommand = new RelayCommand(() => { var p = Services.Dialogs.PickFolder("Default recovery destination", DefaultDestination); if (p is not null) DefaultDestination = p; });
    }

    private static AppSettings Clone(AppSettings a) =>
        System.Text.Json.JsonSerializer.Deserialize<AppSettings>(System.Text.Json.JsonSerializer.Serialize(a))!;

    public string DefaultDestination { get => _s.DefaultDestination; set { _s.DefaultDestination = value; OnPropertyChanged(); } }
    public bool KeepFolderStructure { get => _s.KeepFolderStructure; set { _s.KeepFolderStructure = value; OnPropertyChanged(); } }
    public bool QuickVerifyDuringScan { get => _s.QuickVerifyDuringScan; set { _s.QuickVerifyDuringScan = value; OnPropertyChanged(); } }
    public bool ShowLiveFiles { get => _s.ShowLiveFiles; set { _s.ShowLiveFiles = value; OnPropertyChanged(); } }
    public bool DeepScanIncludeText { get => _s.DeepScanIncludeText; set { _s.DeepScanIncludeText = value; OnPropertyChanged(); } }
    public uint DeepScanAlignment { get => _s.DeepScanAlignment; set { _s.DeepScanAlignment = value is 512 or 4096 ? value : 512; OnPropertyChanged(); } }
    public uint ImageBlockSizeKb { get => _s.ImageBlockSizeKb; set { _s.ImageBlockSizeKb = Math.Clamp(value, 4u, 65536u); OnPropertyChanged(); } }
    public uint ImageRetries { get => _s.ImageRetries; set { _s.ImageRetries = Math.Min(value, 16u); OnPropertyChanged(); } }
    public int PreviewMaxKb { get => _s.PreviewMaxKb; set { _s.PreviewMaxKb = Math.Clamp(value, 64, 65536); OnPropertyChanged(); } }
    public string DataFolder => Services.Paths.Root;
    public uint[] AlignmentOptions { get; } = [512, 4096];

    private string _saved = "";
    public string SavedMessage { get => _saved; set => SetProperty(ref _saved, value); }

    public RelayCommand SaveCommand { get; }
    public RelayCommand ResetCommand { get; }
    public RelayCommand BrowseCommand { get; }

    private void Save()
    {
        try
        {
            Services.SettingsStore.Save(_s);
            Services.Settings = Clone(_s);
            SavedMessage = $"Settings saved at {DateTime.Now:HH:mm:ss}";
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { Error = ex.Message; }
    }
}

public sealed class AboutViewModel : PageViewModel
{
    public override string Key => "About";
    public override string Title => "About";
    public override string Icon => "\uE897";
    public AboutViewModel(MainViewModel shell) : base(shell)
    {
        ExportTroubleshootingCommand = new RelayCommand(ExportTroubleshooting);
        OpenLogsCommand = new RelayCommand(() => Services.Shell.OpenFolder(Services.Paths.Logs));
        RefreshLogCommand = new RelayCommand(() => OnPropertyChanged(nameof(RecentLog)));
    }

    public RelayCommand ExportTroubleshootingCommand { get; }
    public RelayCommand OpenLogsCommand { get; }
    public RelayCommand RefreshLogCommand { get; }
    public string SystemInfo => SystemReport.Build(EngineVersion);
    public string LogFolder => Services.Paths.Logs;
    public string RecentLog => Services.Log.Tail(200) is { Length: > 0 } t ? t : "(no log entries yet)";
    private string _diagMessage = "";
    public string DiagnosticsMessage { get => _diagMessage; set => SetProperty(ref _diagMessage, value); }

    public override void OnNavigatedTo() => OnPropertyChanged(nameof(RecentLog));

    private void ExportTroubleshooting()
    {
        string? path = Services.Dialogs.SaveZipFile("Save troubleshooting package", $"arsh_troubleshooting_{DateTime.Now:yyyyMMdd_HHmm}.zip");
        if (path is null) return;
        try
        {
            var extra = new Dictionary<string, string>();
            try
            {
                extra["disks.txt"] = string.Join(Environment.NewLine, RecoveryEngine.ListDisks().Select(d =>
                    $"{d.Path}  {d.Model}  {Formatting.Bytes(d.Size)}  bus={d.Bus} ssd={d.Ssd} trim={d.Trim} removable={d.Removable} system={d.System} " +
                    $"sectors={d.LogicalSector}/{d.PhysicalSector} volumes={string.Join(",", d.Volumes.Select(v => v.Mount + ":" + v.Fs))}"));
            }
            catch (Exception ex) when (ex is EngineException or DllNotFoundException) { extra["disks.txt"] = "disk list unavailable: " + ex.Message; }
            extra["session.txt"] = $"Source: {Session.SourceTitle}\nResults in memory: {Session.Results.Count}\nQueued jobs: {Session.Queue.Count}\nStatus: {Session.Status}\n";
            var files = TroubleshootingPackage.Create(Services.Paths, path, EngineVersion, extra);
            DiagnosticsMessage = $"Saved {files.Count} item(s) to {path}. It contains settings, logs and system information only: no recovered or scanned file data.";
            Services.Log.Info("troubleshooting package exported: " + path);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { Error = "Could not save the package: " + ex.Message; }
    }

    public string AppVersion => Shell.AppVersion;
    public string EngineVersion { get { try { return RecoveryEngine.Version; } catch (DllNotFoundException) { return "not loaded"; } } }
    public string SsdWarning => Formatting.SsdWarning;
    public string[] Limitations { get; } =
    [
        "SSD TRIM and garbage collection permanently erase deleted data on most SSDs; such files read back as zeros and are reported as not recoverable.",
        "Overwritten sectors cannot be recovered by any software.",
        "BitLocker / EFS encrypted data cannot be recovered without unlocking. NTFS-compressed (LZNT1) files are decompressed during recovery.",
        "Fragmented files found by Deep Scan may be incomplete; they are marked with low confidence and are never reported as verified.",
        "Deleted FAT32 files are assumed to be stored contiguously; the first character of a deleted 8.3 name is lost.",
        "Deep Scan cannot restore original file names or folders.",
        "Quick Scan (names and folders): NTFS (including compressed files and alternate data streams), FAT12/16/32, exFAT, ext2/3/4 and HFS+. APFS and ReFS are only identified (volume names, encryption); use Deep Scan to recover files from them.",
        "ext4: Linux clears a deleted file's size and block list; files are rebuilt from older copies in the ext4 journal when they still exist there, otherwise only the name is shown (Metadata only).",
        "HFS+: deleted files are found only where their catalog record survives in B-tree free space; often only the name remains (Metadata only).",
    ];
}
