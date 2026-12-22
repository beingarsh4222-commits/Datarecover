using System.Globalization;
using System.Text;
using ArshRecovery.Core.Data;
using ArshRecovery.Core.Interop;
using ArshRecovery.Core.Models;

namespace ArshRecovery.Core.Services;

public enum JobState { Queued, Running, Done, DoneWithWarnings, Failed, Cancelled, Skipped }

/// <summary>One file waiting to be recovered (filesystem entry or carved range).</summary>
public sealed class RecoveryJob
{
    public required string DisplayName { get; init; }
    public required string RelativePath { get; init; }   // folder structure below the destination
    public ulong Size { get; init; }
    public FsItem? FsItem { get; init; }
    public CarvedItem? Carved { get; init; }
    public string PreVerification { get; init; } = "NotChecked";
    public string PreStatus { get; init; } = RecoveryStatuses.NotAnalyzed;

    public JobState State { get; set; } = JobState.Queued;
    public double Progress { get; set; }
    public RecoverResult? Result { get; set; }
    public string Message { get; set; } = "";
}

public sealed record QueueSummary(int Total, int Succeeded, int Warnings, int Failed, int Skipped, string? ReportPath);

/// <summary>
/// Recovers queued files one by one. Every file is written to a new file
/// (never overwriting), read back and hash-compared by the engine, and
/// format-validated. Failures do not stop the queue; they are collected in
/// an error report next to the recovered files.
/// </summary>
public sealed class RecoveryQueue
{
    private readonly HistoryRepository? _history;
    private readonly ManualResetEventSlim _gate = new(true);
    public event Action<RecoveryJob>? JobChanged;
    public event Action<bool>? PausedChanged;

    /// <summary>
    /// Pause holds the engine inside its progress callback (between 1 MB blocks),
    /// so a large file pauses mid-way; nothing is lost and the output file stays
    /// a temporary .arshpart file until it is complete and verified.
    /// </summary>
    public bool IsPaused => !_gate.IsSet;
    public void Pause() { if (_gate.IsSet) { _gate.Reset(); PausedChanged?.Invoke(true); } }
    public void Resume() { if (!_gate.IsSet) { _gate.Set(); PausedChanged?.Invoke(false); } }

    private void WaitIfPaused(CancellationToken ct)
    {
        if (!_gate.IsSet) WaitHandle.WaitAny([_gate.WaitHandle, ct.WaitHandle]);
    }

    private sealed class GateProgress(RecoveryQueue q, CancellationToken ct, Action<EngineProgress> report) : IProgress<EngineProgress>
    {
        public void Report(EngineProgress value) { q.WaitIfPaused(ct); report(value); }
    }

    public RecoveryQueue(HistoryRepository? history) { _history = history; }

    public static string BuildRelativePath(string fsPath, bool keepStructure)
    {
        string p = fsPath.Replace('/', '\\').TrimStart('\\');
        if (!keepStructure) return Path.GetFileName(p.Replace('\\', Path.DirectorySeparatorChar));
        var parts = p.Split('\\', StringSplitOptions.RemoveEmptyEntries).Select(SanitizeComponent);
        return Path.Combine(parts.ToArray());
    }

    public static string SanitizeComponent(string s)
    {
        var sb = new StringBuilder(s.Length);
        foreach (char c in s) sb.Append(c < 32 || "<>:\"/\\|?*".Contains(c) ? '_' : c);
        string r = sb.ToString().TrimEnd('.', ' ');
        if (r.Length == 0 || r == "." || r == "..") r = "_";
        // Windows reserved device names.
        string stem = Path.GetFileNameWithoutExtension(r).ToUpperInvariant();
        if (stem is "CON" or "PRN" or "AUX" or "NUL" || (stem.Length == 4 && (stem.StartsWith("COM") || stem.StartsWith("LPT")) && char.IsDigit(stem[3])))
            r = "_" + r;
        return r.Length > 200 ? r[..200] : r;
    }

    public static string CarvedFileName(CarvedItem c) =>
        $"carved_{c.Offset:X12}_{c.Id}.{(string.IsNullOrEmpty(c.Type) ? "bin" : c.Type)}";

    public QueueSummary Run(IReadOnlyList<RecoveryJob> jobs, DiskSource source, FsScanSession? scan, string destination,
        IProgress<(RecoveryJob Job, double Overall)>? progress, CancellationToken ct)
    {
        int ok = 0, warn = 0, failed = 0, skipped = 0;
        ulong totalBytes = (ulong)jobs.Sum(j => (decimal)j.Size);
        ulong doneBytes = 0;
        source.CheckDestination(destination); // authoritative same-disk check before anything is written

        foreach (var job in jobs)
        {
            WaitIfPaused(ct);
            if (ct.IsCancellationRequested) { job.State = JobState.Cancelled; JobChanged?.Invoke(job); continue; }
            if (!RecoveryStatuses.AllowsRecovery(job.PreStatus, job.PreVerification))
            {
                job.State = JobState.Skipped;
                job.Message = "Skipped: " + (job.PreStatus != RecoveryStatuses.NotAnalyzed
                    ? RecoveryStatuses.Display(job.PreStatus) + " - " + RecoveryStatuses.Explain(job.PreStatus)
                    : Formatting.VerificationText(job.PreVerification));
                ++skipped;
                JobChanged?.Invoke(job);
                Record(job, source.Path);
                continue;
            }
            job.State = JobState.Running;
            JobChanged?.Invoke(job);
            ulong jobBase = doneBytes;
            var p = new GateProgress(this, ct, e =>
            {
                job.Progress = e.Fraction;
                double overall = totalBytes == 0 ? 0 : (jobBase + e.Fraction * job.Size) / totalBytes;
                progress?.Report((job, overall));
            });
            try
            {
                string rel = job.RelativePath;
                string dir = Path.Combine(destination, Path.GetDirectoryName(rel) ?? "");
                string name = Path.GetFileName(rel);
                Directory.CreateDirectory(dir);
                RecoverResult r = job.FsItem is not null
                    ? (scan ?? throw new InvalidOperationException("scan session missing")).Recover(job.FsItem.Index, dir, name, p, ct)
                    : source.RecoverCarved(job.Carved!, dir, name, p, ct);
                job.Result = r;
                if (!r.Ok)
                {
                    job.State = JobState.Failed;
                    job.Message = r.Status == RecoveryStatuses.ZeroFilled ? RecoveryStatuses.Display(r.Status) + ": " + r.Error : r.Error;
                    ++failed;
                }
                else
                {
                    bool good = r.HashVerified && r.UnreadableBytes == 0
                        && (r.Status == RecoveryStatuses.Verified
                            || (r.Status == RecoveryStatuses.NotAnalyzed && r.Verification is "StructureValid" or "NoValidator"));
                    job.State = good ? JobState.Done : JobState.DoneWithWarnings;
                    string label = r.Status != RecoveryStatuses.NotAnalyzed ? RecoveryStatuses.Display(r.Status) : Formatting.VerificationText(r.Verification);
                    job.Message = good ? label : $"{label}{(string.IsNullOrEmpty(r.Note) ? "" : " - " + r.Note)}";
                    if (good) ++ok; else ++warn;
                }
            }
            catch (OperationCanceledException)
            {
                job.State = JobState.Cancelled;
                job.Message = "Cancelled";
            }
            catch (DeviceRemovedException ex)
            {
                job.State = JobState.Failed;
                job.Message = ex.Message;
                ++failed;
                JobChanged?.Invoke(job);
                Record(job, source.Path);
                // Source is gone: the remaining jobs cannot succeed.
                foreach (var rest in jobs.Where(j => j.State == JobState.Queued)) { rest.State = JobState.Failed; rest.Message = "Source disk was disconnected"; ++failed; JobChanged?.Invoke(rest); }
                break;
            }
            catch (Exception ex) when (ex is EngineException or IOException or UnauthorizedAccessException)
            {
                job.State = JobState.Failed;
                job.Message = ex.Message;
                ++failed;
            }
            job.Progress = 1;
            doneBytes += job.Size;
            JobChanged?.Invoke(job);
            Record(job, source.Path);
        }

        string? report = null;
        if (failed + warn + skipped > 0)
        {
            try { report = WriteReport(jobs, destination); } catch (IOException) { } catch (UnauthorizedAccessException) { }
        }
        return new QueueSummary(jobs.Count, ok, warn, failed, skipped, report);
    }

    private void Record(RecoveryJob job, string sourcePath)
    {
        if (_history is null || job.State is JobState.Cancelled or JobState.Queued) return;
        _history.Add(new HistoryEntry
        {
            TimestampUtc = DateTime.UtcNow,
            SourcePath = sourcePath,
            ItemName = job.DisplayName,
            ItemPath = job.FsItem?.Path ?? $"offset {job.Carved?.Offset}",
            Origin = job.FsItem is not null ? "filesystem" : "carved",
            OutputPath = job.Result?.Path ?? "",
            Size = job.Result?.Bytes ?? job.Size,
            Sha256 = job.Result?.Sha256 ?? "",
            Verification = job.Result?.Verification ?? job.PreVerification,
            Success = job.State is JobState.Done or JobState.DoneWithWarnings,
            Error = job.State is JobState.Failed or JobState.Skipped ? job.Message : "",
            Note = job.Result?.Note ?? "",
        });
    }

    /// <summary>Writes a plain-text report; never overwrites an existing report.</summary>
    public static string WriteReport(IEnumerable<RecoveryJob> jobs, string destination)
    {
        string stamp = DateTime.Now.ToString("yyyyMMdd_HHmmss", CultureInfo.InvariantCulture);
        string path = Path.Combine(destination, $"ARSH_Recovery_Report_{stamp}.txt");
        for (int i = 1; File.Exists(path); ++i) path = Path.Combine(destination, $"ARSH_Recovery_Report_{stamp} ({i}).txt");
        var sb = new StringBuilder();
        sb.AppendLine("ARSH SSD RECOVERY PRO - recovery report");
        sb.AppendLine($"Created: {DateTime.Now:yyyy-MM-dd HH:mm:ss}");
        sb.AppendLine();
        foreach (var j in jobs)
        {
            sb.AppendLine($"[{j.State}] {j.RelativePath}");
            if (!string.IsNullOrEmpty(j.Message)) sb.AppendLine($"    {j.Message}");
            if (j.Result is { } r)
            {
                if (!string.IsNullOrEmpty(r.Path)) sb.AppendLine($"    output: {r.Path}");
                if (!string.IsNullOrEmpty(r.Sha256)) sb.AppendLine($"    sha256: {r.Sha256}  (read-back verified: {(r.HashVerified ? "yes" : "no")})");
                if (r.UnreadableBytes > 0) sb.AppendLine($"    unreadable bytes zero-filled: {r.UnreadableBytes}");
            }
        }
        sb.AppendLine();
        sb.AppendLine(Formatting.SsdWarning);
        using (var fs = new FileStream(path, FileMode.CreateNew, FileAccess.Write))
        using (var w = new StreamWriter(fs, new UTF8Encoding(false)))
            w.Write(sb.ToString());
        return path;
    }
}
