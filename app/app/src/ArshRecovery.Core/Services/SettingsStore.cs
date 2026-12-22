using System.Text.Json;

namespace ArshRecovery.Core.Services;

public sealed class AppSettings
{
    public string DefaultDestination { get; set; } = "";
    public bool KeepFolderStructure { get; set; } = true;
    public bool QuickVerifyDuringScan { get; set; } = true;
    public bool ShowLiveFiles { get; set; } = false;
    public List<string> DeepScanTypes { get; set; } =
        ["jpg", "png", "gif", "bmp", "tif", "pdf", "doc", "docx", "xlsx", "pptx", "zip", "rar", "7z", "mp4", "mov", "avi", "mkv", "mp3", "wav"];
    public bool DeepScanIncludeText { get; set; } = false;
    public uint DeepScanAlignment { get; set; } = 512;
    public uint ImageBlockSizeKb { get; set; } = 1024;
    public uint ImageRetries { get; set; } = 1;
    public bool WriteErrorReport { get; set; } = true;
    public int PreviewMaxKb { get; set; } = 4096;
}

/// <summary>UI state restored at the next start (state persistence).</summary>
public sealed class AppState
{
    public string LastPage { get; set; } = "Dashboard";
    public string LastSourcePath { get; set; } = "";
    public string LastDestination { get; set; } = "";
    public double WindowWidth { get; set; } = 1280;
    public double WindowHeight { get; set; } = 800;
    public bool WindowMaximized { get; set; }
    public long LastDeepScanSessionId { get; set; }
    /// <summary>Scan Results filters, restored at the next start.</summary>
    public ResultFilterState ResultFilters { get; set; } = new();
}

public sealed class ResultFilterState
{
    public string SearchText { get; set; } = "";
    public string Category { get; set; } = "";
    public string Origin { get; set; } = "";
    public string Status { get; set; } = "";
    public string Size { get; set; } = "";
    public string Date { get; set; } = "";
    public bool DeletedOnly { get; set; } = true;
    public bool HideUnrecoverable { get; set; }
    public bool HideDuplicates { get; set; } = true;
}

/// <summary>JSON file store with atomic replace (write temp, then move).</summary>
public sealed class JsonStore<T> where T : new()
{
    private static readonly JsonSerializerOptions Opts = new() { WriteIndented = true };
    private readonly string _path;
    public JsonStore(string path) { _path = path; }

    public T Load()
    {
        try
        {
            if (!File.Exists(_path)) return new T();
            return JsonSerializer.Deserialize<T>(File.ReadAllText(_path), Opts) ?? new T();
        }
        catch (Exception ex) when (ex is JsonException or IOException or UnauthorizedAccessException)
        {
            // A corrupt settings file must never prevent the app from starting.
            try { File.Move(_path, _path + ".corrupt", overwrite: true); } catch (IOException) { }
            return new T();
        }
    }

    public void Save(T value)
    {
        string tmp = _path + ".tmp";
        File.WriteAllText(tmp, JsonSerializer.Serialize(value, Opts));
        File.Move(tmp, _path, overwrite: true); // our own state file: replace is intended
    }
}
