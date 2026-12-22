namespace ArshRecovery.Presentation.Services;

public interface IDialogService
{
    string? PickFolder(string title, string? initial);
    string? OpenImageFile();
    string? SaveImageFile(string suggestedName, string? initialFolder);
    string? SaveCsvFile(string suggestedName);
    /// <summary>Save dialog offering PDF and CSV; the chosen extension decides the format.</summary>
    string? SaveReportFile(string title, string suggestedName);
    string? SaveZipFile(string title, string suggestedName);
    bool Confirm(string title, string message);
    void ShowError(string title, string message);
    void ShowInfo(string title, string message);
    /// <summary>Explicit, per-disk consent before any raw disk access.</summary>
    bool AskDiskAccessConsent(string diskDescription, bool isSystemDisk);
}

public interface IUiDispatcher
{
    void Post(Action action);
}

public interface IElevationService
{
    bool IsElevated { get; }
    /// <summary>Restarts the app with administrator rights; returns false if the user declined.</summary>
    bool RestartElevated();
}

public interface IShellService
{
    /// <summary>Opens a folder in Explorer. Recovered files themselves are never opened or executed.</summary>
    void OpenFolder(string path);
    void ShowInFolder(string filePath);
}

public interface IDeviceNotifications
{
    event Action? DevicesChanged;
}

/// <summary>Synchronous dispatcher for tests and non-UI hosts.</summary>
public sealed class ImmediateDispatcher : IUiDispatcher
{
    public void Post(Action action) => action();
}
