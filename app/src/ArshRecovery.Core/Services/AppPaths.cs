namespace ArshRecovery.Core.Services;

/// <summary>Per-user storage locations (%LOCALAPPDATA%\ARSH SSD Recovery Pro).</summary>
public sealed class AppPaths
{
    public string Root { get; }
    public string Database => Path.Combine(Root, "arsh.db");
    public string Settings => Path.Combine(Root, "settings.json");
    public string State => Path.Combine(Root, "state.json");
    public string Logs => Path.Combine(Root, "logs");

    public AppPaths(string? root = null)
    {
        Root = root ?? Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "ARSH SSD Recovery Pro");
        Directory.CreateDirectory(Root);
        Directory.CreateDirectory(Logs);
    }
}
