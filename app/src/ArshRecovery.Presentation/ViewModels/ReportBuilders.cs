using System.Globalization;
using ArshRecovery.Core;
using ArshRecovery.Core.Data;
using ArshRecovery.Core.Models;
using ArshRecovery.Core.Services;

namespace ArshRecovery.Presentation.ViewModels;

/// <summary>Builds scan, recovery and history reports from real results (nothing is estimated).</summary>
public static class ReportBuilders
{
    private static string N(ulong v) => v.ToString(CultureInfo.InvariantCulture);
    private static string Now => DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss", CultureInfo.InvariantCulture);

    public static ReportTable Scan(IReadOnlyList<ResultItem> items, string source, string filterDescription)
    {
        var t = new ReportTable
        {
            Title = "Scan report",
            CsvColumns = ["path", "name", "type", "size_bytes", "found_by", "deleted", "status", "confidence", "data_available",
                          "real_data_bytes", "zero_filled_bytes", "unreadable_bytes", "missing_bytes", "zero_regions",
                          "first_zero_offset", "verification", "modified", "notes"],
            PdfColumns = [("Status", 22), ("Data available", 24), ("Conf.", 13), ("Size", 10), ("Type", 5), ("Path", 70)],
        };
        t.Summary.Add(("Generated", Now));
        t.Summary.Add(("Source", source));
        t.Summary.Add(("Files in report", items.Count.ToString("N0", CultureInfo.InvariantCulture)));
        t.Summary.Add(("Filters", filterDescription));
        foreach (var g in items.GroupBy(i => i.RecoveryStatus).OrderBy(g => Array.IndexOf(RecoveryStatuses.All, g.Key)))
            t.Summary.Add((RecoveryStatuses.Display(g.Key), $"{g.Count():N0} file(s), {Formatting.Bytes((ulong)g.Sum(x => (decimal)x.Size))}"));
        foreach (var i in items)
        {
            var a = i.Availability;
            t.CsvRows.Add([
                i.Path, i.Name, i.Type, N(i.Size), i.Origin, i.Deleted ? "yes" : "no", i.RecoveryStatusText, i.ConfidenceText,
                i.DataAvailableText, a is null ? "" : N(a.DataBytes), a is null ? "" : N(a.ZeroBytes),
                a is null ? "" : N(a.UnreadableBytes), a is null ? "" : N(a.MissingBytes), a is null ? "" : N(a.ZeroRegions),
                a is null || a.FirstZeroOffset < 0 ? "" : a.FirstZeroOffset.ToString(CultureInfo.InvariantCulture),
                i.VerificationText, i.Modified, string.IsNullOrEmpty(i.Basis) ? i.Note : i.Note + (i.Note.Length > 0 ? "; " : "") + i.Basis,
            ]);
            t.PdfRows.Add([i.RecoveryStatusText, i.DataAvailableText, i.ConfidenceText, i.SizeText, i.Type, i.Path]);
        }
        t.Notes.Add("Statuses come from measuring the file's data on the source: Verified = all data present and the format validated; " +
                    "Partially recoverable = real data with zero-filled, unreadable or missing parts; Zero-filled = every data block reads " +
                    "as zeros (on SSDs usually TRIM; the content is permanently gone). \"Not analyzed\" files were only header-checked.");
        t.Notes.Add(Formatting.SsdWarning);
        return t;
    }

    public static ReportTable Recovery(IReadOnlyList<RecoveryJob> jobs, string source, string destination)
    {
        var t = new ReportTable
        {
            Title = "Recovery report",
            CsvColumns = ["file", "relative_output_path", "size_bytes", "result", "status", "bytes_written", "unreadable_bytes",
                          "zero_bytes", "sha256", "read_back_verified", "output_path", "message"],
            PdfColumns = [("Result", 16), ("Status", 22), ("Size", 10), ("SHA-256", 16), ("File", 44), ("Message", 50)],
        };
        t.Summary.Add(("Generated", Now));
        t.Summary.Add(("Source", source));
        t.Summary.Add(("Destination", destination));
        foreach (var g in jobs.GroupBy(j => j.State))
            t.Summary.Add((StateText(g.Key), g.Count().ToString("N0", CultureInfo.InvariantCulture)));
        foreach (var j in jobs)
        {
            var r = j.Result;
            string status = r is null ? RecoveryStatuses.Display(j.PreStatus) : RecoveryStatuses.Display(r.Status);
            t.CsvRows.Add([
                j.DisplayName, j.RelativePath, N(j.Size), StateText(j.State), status, r is null ? "" : N(r.Bytes),
                r is null ? "" : N(r.UnreadableBytes), r is null ? "" : N(r.ZeroBytes), r?.Sha256 ?? "",
                r is null ? "" : (r.HashVerified ? "yes" : "no"), r?.Path ?? "", j.Message,
            ]);
            string sha = r?.Sha256 is { Length: > 12 } h ? h[..12] + ".." : r?.Sha256 ?? "";
            t.PdfRows.Add([StateText(j.State), status, Formatting.Bytes(j.Size), sha, j.RelativePath, j.Message]);
        }
        t.Notes.Add("Every recovered file was written to a new file (never overwriting), read back from the destination and " +
                    "compared by SHA-256, then validated for its format. Files that contained no real data were not written.");
        return t;
    }

    public static ReportTable History(IReadOnlyList<HistoryEntry> rows)
    {
        var t = new ReportTable
        {
            Title = "Recovery history",
            CsvColumns = ["time_utc", "source", "item", "item_path", "origin", "output_path", "size_bytes", "sha256", "verification",
                          "success", "error", "note"],
            PdfColumns = [("Time (UTC)", 17), ("OK", 4), ("Size", 10), ("Verification", 22), ("Item", 50), ("Error / note", 45)],
        };
        t.Summary.Add(("Generated", Now));
        t.Summary.Add(("Entries", rows.Count.ToString("N0", CultureInfo.InvariantCulture)));
        t.Summary.Add(("Succeeded", rows.Count(r => r.Success).ToString("N0", CultureInfo.InvariantCulture)));
        foreach (var r in rows)
        {
            string time = r.TimestampUtc.ToString("yyyy-MM-dd HH:mm:ss", CultureInfo.InvariantCulture);
            t.CsvRows.Add([time, r.SourcePath, r.ItemName, r.ItemPath, r.Origin, r.OutputPath, N(r.Size), r.Sha256, r.Verification,
                           r.Success ? "yes" : "no", r.Error, r.Note]);
            t.PdfRows.Add([time, r.Success ? "yes" : "no", Formatting.Bytes(r.Size), Formatting.VerificationText(r.Verification),
                           r.ItemPath.Length > 0 ? r.ItemPath : r.ItemName, r.Error.Length > 0 ? r.Error : r.Note]);
        }
        return t;
    }

    private static string StateText(JobState s) => s switch
    {
        JobState.Done => "Recovered",
        JobState.DoneWithWarnings => "Recovered (warnings)",
        _ => s.ToString(),
    };
}
