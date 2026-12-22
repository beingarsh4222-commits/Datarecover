using ArshRecovery.Core.Services;
using ArshRecovery.Presentation.Services;
using ArshRecovery.Presentation.ViewModels;

namespace ArshRecovery.Tests;

/// <summary>Access to the synthetic fixtures shared with the native test suite.</summary>
public static class Fixtures
{
    public static string Dir => Path.Combine(AppContext.BaseDirectory, "fixtures");

    /// <summary>Expands a sparse .afx fixture to a raw image file in <paramref name="dir"/>.</summary>
    public static string Materialize(string afx, string dir)
    {
        string outPath = Path.Combine(dir, Path.GetFileNameWithoutExtension(afx) + ".img");
        using var input = new BinaryReader(File.OpenRead(Path.Combine(Dir, afx)));
        if (new string(input.ReadChars(8)) != "ARSHFIX1") throw new InvalidDataException("bad fixture");
        ulong total = input.ReadUInt64();
        uint sector = input.ReadUInt32();
        ulong runs = input.ReadUInt64();
        using var output = new FileStream(outPath, FileMode.CreateNew, FileAccess.Write);
        output.SetLength((long)total);
        for (ulong i = 0; i < runs; ++i)
        {
            ulong start = input.ReadUInt64();
            uint count = input.ReadUInt32();
            output.Position = (long)(start * sector);
            output.Write(input.ReadBytes((int)(count * sector)));
        }
        return outPath;
    }

    public static List<string[]> Manifest(string fixture, string kind) =>
        File.ReadAllLines(Path.Combine(Dir, "manifest.tsv")).Select(l => l.Split('\t'))
            .Where(f => f.Length >= 2 && f[0] == fixture && f[1] == kind).ToList();

    public static string Sha256(string file)
    {
        using var s = File.OpenRead(file);
        return Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(s)).ToLowerInvariant();
    }
}

public sealed class TempDir : IDisposable
{
    public string Path { get; } = System.IO.Path.Combine(System.IO.Path.GetTempPath(), "arsh_net_" + Guid.NewGuid().ToString("N"));
    public TempDir() { Directory.CreateDirectory(Path); }
    public string Sub(string name) { var p = System.IO.Path.Combine(Path, name); Directory.CreateDirectory(p); return p; }
    public void Dispose() { try { Directory.Delete(Path, true); } catch (IOException) { } catch (UnauthorizedAccessException) { } }
}

public sealed class FakeDialogs : IDialogService
{
    public string? Folder, ImageFile, SaveImage, Csv;
    public bool ConfirmAnswer = true, ConsentAnswer = true;
    public int ConsentAsked;
    public List<string> Errors { get; } = new();
    public string? PickFolder(string title, string? initial) => Folder;
    public string? OpenImageFile() => ImageFile;
    public string? SaveImageFile(string suggestedName, string? initialFolder) => SaveImage;
    public string? SaveCsvFile(string suggestedName) => Csv;
    public string? Report, Zip;
    public string? SaveReportFile(string title, string suggestedName) => Report;
    public string? SaveZipFile(string title, string suggestedName) => Zip;
    public bool Confirm(string title, string message) => ConfirmAnswer;
    public void ShowError(string title, string message) => Errors.Add(message);
    public void ShowInfo(string title, string message) { }
    public bool AskDiskAccessConsent(string d, bool sys) { ConsentAsked++; return ConsentAnswer; }
}

public sealed class FakeElevation : IElevationService
{
    public bool IsElevated { get; set; } = true;
    public int Restarts;
    public bool RestartElevated() { Restarts++; return true; }
}

public sealed class FakeShell : IShellService
{
    public List<string> Opened { get; } = new();
    public void OpenFolder(string path) => Opened.Add(path);
    public void ShowInFolder(string filePath) => Opened.Add(filePath);
}

/// <summary>Builds a fully wired MainViewModel against a temp data folder.</summary>
public sealed class AppHarness : IDisposable
{
    public TempDir Temp { get; } = new();
    public FakeDialogs Dialogs { get; } = new();
    public FakeElevation Elevation { get; } = new();
    public FakeShell Shell { get; } = new();
    public AppServices Services { get; }
    public MainViewModel Main { get; }

    public AppHarness() : this(null) { }

    /// <summary>Starts the app on an existing data folder (simulates the next start of the app).</summary>
    public AppHarness(string? appDataRoot)
    {
        Services = AppServices.Create(new AppPaths(appDataRoot ?? Temp.Sub("appdata")), Dialogs, new ImmediateDispatcher(), Elevation, Shell, null);
        Main = new MainViewModel(Services);
    }

    public void Dispose()
    {
        Main.Dispose();
        Services.Dispose();
        Temp.Dispose();
    }
}
