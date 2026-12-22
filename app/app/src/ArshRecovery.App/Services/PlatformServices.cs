using System.Diagnostics;
using System.IO;
using System.Security.Principal;
using System.Windows;
using System.Windows.Interop;
using System.Windows.Threading;
using ArshRecovery.Presentation.Services;
using Microsoft.Win32;

namespace ArshRecovery.App.Services;

public sealed class WpfDispatcher(Dispatcher d) : IUiDispatcher
{
    public void Post(Action action)
    {
        if (d.CheckAccess()) action();
        else d.BeginInvoke(action, DispatcherPriority.Background);
    }
}

public sealed class WpfDialogService(Window owner) : IDialogService
{
    public string? PickFolder(string title, string? initial)
    {
        var dlg = new OpenFolderDialog { Title = title, Multiselect = false };
        if (!string.IsNullOrEmpty(initial) && Directory.Exists(initial)) dlg.InitialDirectory = initial;
        return dlg.ShowDialog(owner) == true ? dlg.FolderName : null;
    }

    public string? OpenImageFile()
    {
        var dlg = new OpenFileDialog
        {
            Title = "Open disk image (read-only)",
            Filter = "Disk images (*.img;*.dd;*.raw;*.bin;*.iso)|*.img;*.dd;*.raw;*.bin;*.iso|All files (*.*)|*.*",
            CheckFileExists = true,
        };
        return dlg.ShowDialog(owner) == true ? dlg.FileName : null;
    }

    public string? SaveImageFile(string suggestedName, string? initialFolder)
    {
        var dlg = new SaveFileDialog
        {
            Title = "Save disk image (choose a different physical disk)",
            Filter = "Raw disk image (*.img)|*.img",
            FileName = suggestedName,
            OverwritePrompt = true,
            AddExtension = true,
        };
        if (!string.IsNullOrEmpty(initialFolder) && Directory.Exists(initialFolder)) dlg.InitialDirectory = initialFolder;
        return dlg.ShowDialog(owner) == true ? dlg.FileName : null;
    }

    public string? SaveReportFile(string title, string suggestedName)
    {
        var dlg = new SaveFileDialog
        {
            Title = title, Filter = "PDF report (*.pdf)|*.pdf|CSV spreadsheet (*.csv)|*.csv", FileName = suggestedName,
            OverwritePrompt = true, AddExtension = true, DefaultExt = ".pdf",
        };
        return dlg.ShowDialog(owner) == true ? dlg.FileName : null;
    }

    public string? SaveZipFile(string title, string suggestedName)
    {
        var dlg = new SaveFileDialog { Title = title, Filter = "ZIP archive (*.zip)|*.zip", FileName = suggestedName, OverwritePrompt = true, DefaultExt = ".zip" };
        return dlg.ShowDialog(owner) == true ? dlg.FileName : null;
    }

    public string? SaveCsvFile(string suggestedName)
    {
        var dlg = new SaveFileDialog { Title = "Export history", Filter = "CSV (*.csv)|*.csv", FileName = suggestedName, OverwritePrompt = true };
        return dlg.ShowDialog(owner) == true ? dlg.FileName : null;
    }

    public bool Confirm(string title, string message) =>
        MessageBox.Show(owner, message, title, MessageBoxButton.YesNo, MessageBoxImage.Question) == MessageBoxResult.Yes;

    public void ShowError(string title, string message) => MessageBox.Show(owner, message, title, MessageBoxButton.OK, MessageBoxImage.Error);
    public void ShowInfo(string title, string message) => MessageBox.Show(owner, message, title, MessageBoxButton.OK, MessageBoxImage.Information);

    public bool AskDiskAccessConsent(string diskDescription, bool isSystemDisk)
    {
        var dlg = new ConsentDialog(diskDescription, isSystemDisk) { Owner = owner };
        return dlg.ShowDialog() == true;
    }
}

public sealed class ElevationService : IElevationService
{
    public bool IsElevated
    {
        get
        {
            using var id = WindowsIdentity.GetCurrent();
            return new WindowsPrincipal(id).IsInRole(WindowsBuiltInRole.Administrator);
        }
    }

    public bool RestartElevated()
    {
        string? exe = Environment.ProcessPath;
        if (exe is null) return false;
        try
        {
            Process.Start(new ProcessStartInfo(exe) { UseShellExecute = true, Verb = "runas" });
            Application.Current.Shutdown();
            return true;
        }
        catch (System.ComponentModel.Win32Exception)
        {
            return false; // user declined the UAC prompt
        }
    }
}

/// <summary>
/// Shows folders in Explorer. Recovered files are untrusted, so the app never
/// opens or executes them; it only reveals their location.
/// </summary>
public sealed class ShellService : IShellService
{
    public void OpenFolder(string path)
    {
        if (!Directory.Exists(path)) return;
        Process.Start(new ProcessStartInfo("explorer.exe") { ArgumentList = { path }, UseShellExecute = false });
    }

    public void ShowInFolder(string filePath)
    {
        if (!File.Exists(filePath)) { OpenFolder(Path.GetDirectoryName(filePath) ?? ""); return; }
        Process.Start(new ProcessStartInfo("explorer.exe") { Arguments = $"/select,\"{filePath}\"", UseShellExecute = false });
    }
}

/// <summary>Raises DevicesChanged on WM_DEVICECHANGE (disk arrival/removal), debounced.</summary>
public sealed class DeviceNotificationService : IDeviceNotifications
{
    private const int WM_DEVICECHANGE = 0x0219;
    private const int DBT_DEVICEARRIVAL = 0x8000, DBT_DEVICEREMOVECOMPLETE = 0x8004, DBT_DEVNODES_CHANGED = 0x0007;
    private readonly DispatcherTimer _debounce;
    public event Action? DevicesChanged;

    public DeviceNotificationService(Window window)
    {
        _debounce = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(1200) };
        _debounce.Tick += (_, _) => { _debounce.Stop(); DevicesChanged?.Invoke(); };
        window.SourceInitialized += (_, _) =>
        {
            var src = HwndSource.FromHwnd(new WindowInteropHelper(window).Handle);
            src?.AddHook(Hook);
        };
    }

    private IntPtr Hook(IntPtr hwnd, int msg, IntPtr wParam, IntPtr lParam, ref bool handled)
    {
        if (msg == WM_DEVICECHANGE)
        {
            int ev = wParam.ToInt32();
            if (ev is DBT_DEVICEARRIVAL or DBT_DEVICEREMOVECOMPLETE or DBT_DEVNODES_CHANGED)
            {
                _debounce.Stop();
                _debounce.Start();
            }
        }
        return IntPtr.Zero;
    }
}
