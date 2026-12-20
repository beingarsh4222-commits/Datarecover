using System.Collections.ObjectModel;
using ArshRecovery.Core;
using ArshRecovery.Core.Interop;
using ArshRecovery.Presentation.Mvvm;

namespace ArshRecovery.Presentation.ViewModels;

public abstract class PageViewModel : ObservableObject
{
    protected PageViewModel(MainViewModel shell) { Shell = shell; }
    public MainViewModel Shell { get; }
    public AppServices Services => Shell.Services;
    public SessionState Session => Shell.Session;
    public abstract string Key { get; }
    public abstract string Title { get; }
    public abstract string Icon { get; }   // Segoe Fluent Icons glyph
    public virtual void OnNavigatedTo() { }

    private string _error = "";
    public string Error { get => _error; set { if (SetProperty(ref _error, value)) OnPropertyChanged(nameof(HasError)); } }
    public bool HasError => !string.IsNullOrEmpty(_error);

    /// <summary>Common handling for engine errors raised by commands.</summary>
    protected void HandleError(Exception ex)
    {
        Error = ex switch
        {
            DeviceRemovedException => "The source disk was disconnected. Reconnect it and select it again; interrupted operations can be resumed.",
            AccessDeniedException => "Administrator rights are required to read physical disks. Use \"Restart as administrator\" on the Drive Selection screen.",
            SameDiskDestinationException s => s.Message,
            _ => ex.Message,
        };
        if (ex is DeviceRemovedException) Session.SourceLost = true;
    }
}

public sealed class MainViewModel : ObservableObject, IDisposable
{
    private PageViewModel _current;

    public AppServices Services { get; }
    public SessionState Session { get; } = new();
    public ObservableCollection<PageViewModel> Pages { get; } = new();

    public DashboardViewModel Dashboard { get; }
    public DriveSelectionViewModel Drives { get; }
    public DiskInfoViewModel DiskInfo { get; }
    public DiskImagingViewModel Imaging { get; }
    public QuickScanViewModel QuickScan { get; }
    public DeepScanViewModel DeepScan { get; }
    public ScanResultsViewModel Results { get; }
    public FilePreviewViewModel Preview { get; }
    public RecoveryManagerViewModel Recovery { get; }
    public RecoveryHistoryViewModel History { get; }
    public SettingsViewModel Settings { get; }
    public AboutViewModel About { get; }

    public RelayCommand NavigateCommand { get; }

    public MainViewModel(AppServices services)
    {
        Services = services;
        Dashboard = new(this); Drives = new(this); DiskInfo = new(this); Imaging = new(this);
        QuickScan = new(this); DeepScan = new(this); Results = new(this); Preview = new(this);
        Recovery = new(this); History = new(this); Settings = new(this); About = new(this);
        foreach (var p in new PageViewModel[] { Dashboard, Drives, DiskInfo, Imaging, QuickScan, DeepScan, Results, Preview, Recovery, History, Settings, About })
            Pages.Add(p);
        NavigateCommand = new RelayCommand(k => Navigate(k as string ?? "Dashboard"));
        _current = Pages.FirstOrDefault(p => p.Key == services.State.LastPage) ?? Dashboard;
        // Screens that need a source fall back to the dashboard after a restart.
        if (_current is not (DashboardViewModel or DriveSelectionViewModel or RecoveryHistoryViewModel or SettingsViewModel or AboutViewModel or DeepScanViewModel))
            _current = Dashboard;
        Session.QueueRequested += items => { Recovery.Enqueue(items); Navigate("Recovery"); };
        Session.SourceChanged += () => OnPropertyChanged(nameof(SourceTitle));
        if (services.Devices is not null) services.Devices.DevicesChanged += () => services.Dispatcher.Post(Drives.OnDevicesChanged);
        _current.OnNavigatedTo();
    }

    public PageViewModel CurrentPage
    {
        get => _current;
        set
        {
            if (value is null || !SetProperty(ref _current, value)) return;
            Services.State.LastPage = value.Key;
            value.OnNavigatedTo();
        }
    }

    public string SourceTitle => Session.SourceTitle;
    public string AppVersion => typeof(MainViewModel).Assembly.GetName().Version?.ToString(3) ?? "1.0.0";
    public string SsdWarning => Formatting.SsdWarning;

    public void Navigate(string key)
    {
        var p = Pages.FirstOrDefault(x => x.Key == key);
        if (p is not null) CurrentPage = p;
    }

    public void Dispose()
    {
        Services.SaveState();
        Session.Dispose();
    }
}
