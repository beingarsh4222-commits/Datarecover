using ArshRecovery.Core.Data;
using ArshRecovery.Core.Services;
using ArshRecovery.Presentation.Services;

namespace ArshRecovery.Presentation.ViewModels;

/// <summary>Everything the view models need, wired once at startup.</summary>
public sealed class AppServices : IDisposable
{
    public required AppPaths Paths { get; init; }
    public required AppDatabase Database { get; init; }
    public required HistoryRepository History { get; init; }
    public required DeepScanRepository DeepScans { get; init; }
    public required JsonStore<AppSettings> SettingsStore { get; init; }
    public required JsonStore<AppState> StateStore { get; init; }
    public required AppSettings Settings { get; set; }
    public required AppState State { get; init; }
    public required IDialogService Dialogs { get; init; }
    public required IUiDispatcher Dispatcher { get; init; }
    public required IElevationService Elevation { get; init; }
    public required IShellService Shell { get; init; }
    public required IDriveProbe DriveProbe { get; init; }
    public IDeviceNotifications? Devices { get; init; }
    /// <summary>Diagnostic log (logs folder). Never contains file contents.</summary>
    public required DiagnosticLog Log { get; init; }

    public static AppServices Create(AppPaths paths, IDialogService dialogs, IUiDispatcher dispatcher, IElevationService elevation,
        IShellService shell, IDeviceNotifications? devices, IDriveProbe? probe = null)
    {
        var db = new AppDatabase(paths.Database);
        var settings = new JsonStore<AppSettings>(paths.Settings);
        var state = new JsonStore<AppState>(paths.State);
        var deep = new DeepScanRepository(db);
        deep.MarkRunningAsInterrupted(); // scans that were running when the app last exited
        return new AppServices
        {
            Paths = paths, Database = db, History = new HistoryRepository(db), DeepScans = deep,
            SettingsStore = settings, StateStore = state, Settings = settings.Load(), State = state.Load(),
            Dialogs = dialogs, Dispatcher = dispatcher, Elevation = elevation, Shell = shell, Devices = devices,
            DriveProbe = probe ?? new SystemDriveProbe(),
            Log = new DiagnosticLog(paths.Logs),
        };
    }

    public void SaveState() { try { StateStore.Save(State); } catch (IOException) { } catch (UnauthorizedAccessException) { } }

    public void Dispose() => Database.Dispose();
}
