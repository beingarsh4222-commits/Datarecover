using System.Globalization;
using System.IO.Compression;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;

namespace ArshRecovery.Core.Services;

/// <summary>
/// Diagnostic log: one file per day in the logs folder (arsh_yyyyMMdd.log),
/// size-capped, old files removed after 30 days. Never logs file contents.
/// </summary>
public sealed class DiagnosticLog
{
    private readonly string _dir;
    private readonly object _lock = new();
    private const long MaxBytes = 5L << 20;

    public DiagnosticLog(string logsDirectory)
    {
        _dir = logsDirectory;
        try
        {
            Directory.CreateDirectory(_dir);
            foreach (var f in Directory.GetFiles(_dir, "arsh_*.log"))
                if (File.GetLastWriteTimeUtc(f) < DateTime.UtcNow.AddDays(-30)) File.Delete(f);
        }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
    }

    public string CurrentFile => Path.Combine(_dir, $"arsh_{DateTime.Now:yyyyMMdd}.log");

    public void Info(string message) => Write("INFO ", message);
    public void Warn(string message) => Write("WARN ", message);
    public void Error(string message, Exception? ex = null) => Write("ERROR", ex is null ? message : message + " | " + ex);

    private void Write(string level, string message)
    {
        string line = $"{DateTime.Now:yyyy-MM-dd HH:mm:ss.fff} {level} {message.Replace("\r", " ").Replace("\n", " | ")}\r\n";
        lock (_lock)
        {
            try
            {
                string f = CurrentFile;
                if (File.Exists(f) && new FileInfo(f).Length > MaxBytes)
                {
                    File.Move(f, f + ".1", overwrite: true); // our own log file: rotation replaces the previous .1
                }
                File.AppendAllText(f, line, Encoding.UTF8);
            }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
        }
    }

    /// <summary>The last lines of today's (or the newest) log, for the Diagnostics panel.</summary>
    public string Tail(int lines = 200)
    {
        lock (_lock)
        {
            try
            {
                var file = Directory.GetFiles(_dir, "arsh_*.log").OrderByDescending(File.GetLastWriteTimeUtc).FirstOrDefault();
                if (file is null) return "";
                using var fs = new FileStream(file, FileMode.Open, FileAccess.Read, FileShare.ReadWrite);
                using var r = new StreamReader(fs);
                var q = new Queue<string>();
                string? l;
                while ((l = r.ReadLine()) is not null) { q.Enqueue(l); if (q.Count > lines) q.Dequeue(); }
                return string.Join(Environment.NewLine, q);
            }
            catch (IOException) { return ""; }
            catch (UnauthorizedAccessException) { return ""; }
        }
    }
}

public static class SystemReport
{
    public static string AppVersion =>
        Assembly.GetEntryAssembly()?.GetCustomAttribute<AssemblyInformationalVersionAttribute>()?.InformationalVersion?.Split('+')[0]
        ?? typeof(SystemReport).Assembly.GetName().Version?.ToString() ?? "unknown";

    /// <summary>Version and environment information (no personal data, no file contents).</summary>
    public static string Build(string engineVersion)
    {
        var sb = new StringBuilder();
        sb.AppendLine("ARSH SSD Recovery Pro - system information");
        sb.AppendLine($"Generated:        {DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss zzz", CultureInfo.InvariantCulture)}");
        sb.AppendLine($"App version:      {AppVersion}");
        sb.AppendLine($"Engine:           {engineVersion}");
        sb.AppendLine($"OS:               {RuntimeInformation.OSDescription} ({RuntimeInformation.OSArchitecture})");
        sb.AppendLine($".NET runtime:     {RuntimeInformation.FrameworkDescription}");
        sb.AppendLine($"Process:          {RuntimeInformation.ProcessArchitecture}, 64-bit={Environment.Is64BitProcess}");
        sb.AppendLine($"CPU cores:        {Environment.ProcessorCount}");
        sb.AppendLine($"Culture:          {CultureInfo.CurrentCulture.Name} / UI {CultureInfo.CurrentUICulture.Name}");
        return sb.ToString();
    }
}

public static class CrashReporter
{
    /// <summary>Writes logs/crash_yyyyMMdd_HHmmss.txt and returns its path (null if it could not be written).</summary>
    public static string? Write(string logsDirectory, Exception ex, string engineVersion, DiagnosticLog? log)
    {
        try
        {
            Directory.CreateDirectory(logsDirectory);
            string path = Path.Combine(logsDirectory, $"crash_{DateTime.Now:yyyyMMdd_HHmmss_fff}.txt");
            var sb = new StringBuilder();
            sb.AppendLine(SystemReport.Build(engineVersion));
            sb.AppendLine("Exception:");
            sb.AppendLine(ex.ToString());
            sb.AppendLine();
            sb.AppendLine("Recent log:");
            sb.AppendLine(log?.Tail(60) ?? "");
            File.WriteAllText(path, sb.ToString(), Encoding.UTF8);
            log?.Error("crash report written: " + Path.GetFileName(path), ex);
            return path;
        }
        catch (IOException) { return null; }
        catch (UnauthorizedAccessException) { return null; }
    }
}

public static class TroubleshootingPackage
{
    /// <summary>
    /// Creates a .zip for support: system information, settings, UI state, the
    /// recent diagnostic logs and crash reports, plus any extra text entries
    /// (e.g. the disk list). It contains no recovered or scanned file data.
    /// </summary>
    public static IReadOnlyList<string> Create(AppPaths paths, string zipPath, string engineVersion,
        IReadOnlyDictionary<string, string>? extra = null)
    {
        var added = new List<string>();
        string tmp = zipPath + ".tmp";
        using (var fs = new FileStream(tmp, FileMode.Create, FileAccess.Write))
        using (var zip = new ZipArchive(fs, ZipArchiveMode.Create))
        {
            void Text(string name, string content)
            {
                var e = zip.CreateEntry(name, CompressionLevel.Optimal);
                using var w = new StreamWriter(e.Open(), new UTF8Encoding(false));
                w.Write(content);
                added.Add(name);
            }
            void FileEntry(string name, string path)
            {
                try
                {
                    using var src = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite);
                    var e = zip.CreateEntry(name, CompressionLevel.Optimal);
                    using var dst = e.Open();
                    src.CopyTo(dst);
                    added.Add(name);
                }
                catch (IOException) { }
                catch (UnauthorizedAccessException) { }
            }
            Text("system.txt", SystemReport.Build(engineVersion));
            if (File.Exists(paths.Settings)) FileEntry("settings.json", paths.Settings);
            if (File.Exists(paths.State)) FileEntry("state.json", paths.State);
            if (Directory.Exists(paths.Logs))
            {
                var logs = Directory.GetFiles(paths.Logs, "arsh_*.log*").OrderByDescending(File.GetLastWriteTimeUtc).Take(7);
                var crashes = Directory.GetFiles(paths.Logs, "crash_*.txt").OrderByDescending(File.GetLastWriteTimeUtc).Take(10);
                var older = Directory.GetFiles(paths.Logs, "error_*.log").OrderByDescending(File.GetLastWriteTimeUtc).Take(5);
                foreach (var f in logs.Concat(crashes).Concat(older)) FileEntry("logs/" + Path.GetFileName(f), f);
            }
            if (extra is not null) foreach (var kv in extra) Text(kv.Key, kv.Value);
        }
        File.Move(tmp, zipPath, overwrite: true); // the user chose this file name in a Save dialog
        return added;
    }
}
