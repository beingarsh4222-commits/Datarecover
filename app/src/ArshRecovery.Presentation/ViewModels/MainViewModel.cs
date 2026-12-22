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
        if (ex is not OperationCanceledException) Services.Log.Error($"[{Key}] {Error}", ex);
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
    public RelayCommand BackCommand { get; }
    public RelayCommand ForwardCommand { get; }

    // Navigation history. Pages are long-lived view models, so returning to a
    // page shows it exactly as it was left (results, filters, ticks, progress
    // of running scans); navigating never starts, stops or restarts work.
    private const int MaxHistory = 100;
    private readonly List<PageViewModel> _back = new();
    private readonly List<PageViewModel> _forward = new();
    private bool _historyMove;

    public MainViewModel(AppServices services)
    {
        Services = services;
        Dashboard = new(this); Drives = new(this); DiskInfo = new(this); Imaging = new(this);
        QuickScan = new(this); DeepScan = new(this); Results = new(this); Preview = new(this);
        Recovery = new(this); History = new(this); Settings = new(this); About = new(this);
        foreach (var p in new PageViewModel[] { Dashboard, Drives, DiskInfo, Imaging, QuickScan, DeepScan, Results, Preview, Recovery, History, Settings, About })
            Pages.Add(p);
        NavigateCommand = new RelayCommand(k => Navigate(k as string ?? "Dashboard"));
        BackCommand = new RelayCommand(GoBack, () => CanGoBack);
        ForwardCommand = new RelayCommand(GoForward, () => CanGoForward);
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
            if (value is null || ReferenceEquals(value, _current)) return; // no duplicate history entries
            if (!_historyMove)
            {
                _back.Add(_current);
                if (_back.Count > MaxHistory) _back.RemoveAt(0);
                _forward.Clear();
            }
            SetProperty(ref _current, value);
            Services.State.LastPage = value.Key;
            RaiseHistory();
            value.OnNavigatedTo();
        }
    }

    public bool CanGoBack => _back.Count > 0;
    public bool CanGoForward => _forward.Count > 0;
    public string BackToolTip => CanGoBack ? $"Back to {_back[^1].Title} (Alt+Left)" : "Back";
    public string ForwardToolTip => CanGoForward ? $"Forward to {_forward[^1].Title} (Alt+Right)" : "Forward";
    public IReadOnlyList<string> BackHistory => _back.Select(p => p.Key).ToList();
    public IReadOnlyList<string> ForwardHistory => _forward.Select(p => p.Key).ToList();

    public void GoBack()
    {
        if (_back.Count == 0) return;
        var target = _back[^1];
        _back.RemoveAt(_back.Count - 1);
        _forward.Add(_current);
        Move(target);
    }

    public void GoForward()
    {
        if (_forward.Count == 0) return;
        var target = _forward[^1];
        _forward.RemoveAt(_forward.Count - 1);
        _back.Add(_current);
        Move(target);
    }

    private void Move(PageViewModel target)
    {
        _historyMove = true;
        try { CurrentPage = target; }
        finally { _historyMove = false; }
        RaiseHistory();
    }

    private void RaiseHistory()
    {
        OnPropertyChanged(nameof(CanGoBack)); OnPropertyChanged(nameof(CanGoForward));
        OnPropertyChanged(nameof(BackToolTip)); OnPropertyChanged(nameof(ForwardToolTip));
        BackCommand?.Raise(); ForwardCommand?.Raise();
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
