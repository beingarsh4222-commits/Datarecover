using System.IO;
using System.Windows;
using System.Windows.Threading;
using ArshRecovery.App.Services;
using ArshRecovery.Core.Services;
using ArshRecovery.Presentation.ViewModels;

namespace ArshRecovery.App;

public partial class App : Application
{
    private AppServices? _services;
    private MainViewModel? _main;
    private AppPaths? _paths;

    protected override void OnStartup(StartupEventArgs e)
    {
        base.OnStartup(e);
        _paths = new AppPaths();
        DispatcherUnhandledException += OnUnhandled;
        AppDomain.CurrentDomain.UnhandledException += (_, a) => Log(a.ExceptionObject as Exception);
        TaskScheduler.UnobservedTaskException += (_, a) => { Log(a.Exception); a.SetObserved(); };

        var window = new MainWindow();
        var devices = new DeviceNotificationService(window);
        _services = AppServices.Create(_paths, new WpfDialogService(window), new WpfDispatcher(Dispatcher), new ElevationService(),
            new ShellService(), devices);
        _main = new MainViewModel(_services);
        window.DataContext = _main;
        window.RestoreState(_services.State);
        MainWindow = window;
        window.Show();
    }

    protected override void OnExit(ExitEventArgs e)
    {
        if (MainWindow is MainWindow w && _services is not null) w.SaveState(_services.State);
        _main?.Dispose();
        _services?.Dispose();
        base.OnExit(e);
    }

    private void OnUnhandled(object sender, DispatcherUnhandledExceptionEventArgs e)
    {
        Log(e.Exception);
        MessageBox.Show(MainWindow!, "An unexpected error occurred:\n\n" + e.Exception.Message +
                        "\n\nThe source disk was not modified. Details were written to the log folder.",
            "ARSH SSD Recovery Pro", MessageBoxButton.OK, MessageBoxImage.Error);
        e.Handled = true;
    }

    private void Log(Exception? ex)
    {
        if (ex is null || _paths is null) return;
        try { File.AppendAllText(Path.Combine(_paths.Logs, $"error_{DateTime.Now:yyyyMMdd}.log"), $"[{DateTime.Now:O}] {ex}\r\n\r\n"); }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
    }
}
