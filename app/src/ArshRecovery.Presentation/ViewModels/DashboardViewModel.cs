using System.Collections.ObjectModel;
using ArshRecovery.Core;
using ArshRecovery.Core.Data;
using ArshRecovery.Core.Interop;
using ArshRecovery.Presentation.Mvvm;

namespace ArshRecovery.Presentation.ViewModels;

public sealed class DashboardViewModel : PageViewModel
{
    public override string Key => "Dashboard";
    public override string Title => "Welcome";
    public override string Icon => "\uE80F";

    public ObservableCollection<HistoryEntry> RecentRecoveries { get; } = new();
    private int _resumable;
    public int ResumableScans { get => _resumable; set => SetProperty(ref _resumable, value); }
    private string _engineVersion = "";
    public string EngineVersion { get => _engineVersion; set => SetProperty(ref _engineVersion, value); }

    public RelayCommand StartCommand { get; }
    public RelayCommand OpenImageCommand { get; }
    public RelayCommand ResumeCommand { get; }

    public DashboardViewModel(MainViewModel shell) : base(shell)
    {
        StartCommand = new RelayCommand(() => Shell.Navigate("Drives"));
        OpenImageCommand = new RelayCommand(() => { Shell.Navigate("Drives"); Shell.Drives.OpenImageCommand.Execute(null); });
        ResumeCommand = new RelayCommand(() => Shell.Navigate("DeepScan"), () => ResumableScans > 0);
    }

    public string SsdWarning => Formatting.SsdWarning;

    public override void OnNavigatedTo()
    {
        try { EngineVersion = RecoveryEngine.Version; }
        catch (DllNotFoundException) { EngineVersion = "Engine not found (ArshEngine.dll missing)"; }
        RecentRecoveries.Clear();
        foreach (var h in Services.History.List(8)) RecentRecoveries.Add(h);
        ResumableScans = Services.DeepScans.Resumable().Count;
        ResumeCommand.Raise();
    }
}
