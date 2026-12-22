using System.IO.Compression;
using System.Text;
using ArshRecovery.Core.Interop;
using ArshRecovery.Core.Models;
using ArshRecovery.Core.Services;
using ArshRecovery.Presentation.ViewModels;
using Xunit;

namespace ArshRecovery.Tests;

/// <summary>Phase 3: reports (PDF/CSV), diagnostics, crash reports, troubleshooting export, size/date filters and saved filters.</summary>
public class Phase3Tests : IDisposable
{
    private readonly TempDir _t = new();
    private readonly AppHarness _h = new();
    public void Dispose() { _h.Dispose(); _t.Dispose(); }

    private static ResultItem Item(int i, string name, ulong size, long modified = 0, string status = RecoveryStatuses.Verified) =>
        new(new FsItem
        {
            Index = (ulong)i, Name = name, Path = "\\Docs\\" + name, Size = size, Deleted = true, Modified = modified,
            Verification = "StructureValid", Status = status, Analyzed = true, Confidence = 100, DataBytes = size,
            Type = Path.GetExtension(name).TrimStart('.'),
        });

    private static ReportTable Sample()
    {
        var items = new List<ResultItem>
        {
            Item(1, "report (final).pdf", 1000),
            Item(2, "=HYPERLINK(evil).xlsx", 2000, status: RecoveryStatuses.ZeroFilled),
            Item(3, "Résumé, \"draft\".docx", 3000, status: RecoveryStatuses.Partial),
            Item(4, "日本語.txt", 10),
        };
        for (int i = 0; i < 300; ++i) items.Add(Item(10 + i, $"bulk_{i}.jpg", (ulong)(i * 1000)));
        return ReportBuilders.Scan(items, "test image (sample)", "none");
    }

    // ------------------------------------------------------------ reports

    [Fact]
    public void PdfReportIsAValidPdfCheckedByTheEngine()
    {
        string path = Path.Combine(_t.Path, "report.pdf");
        ReportWriter.Write(Sample(), path);
        var v = RecoveryEngine.ValidateFile(path);
        Assert.Equal("StructureValid", v.Verification); // every xref entry points at its object
        string text = Encoding.Latin1.GetString(File.ReadAllBytes(path));
        Assert.StartsWith("%PDF-1.4", text);
        Assert.Contains("/Count ", text);
        Assert.Contains("Scan report", text);
        Assert.Contains("R\u00e9sum\u00e9", text);       // Latin-1 kept
        Assert.Contains("???.txt", text);                  // CJK cannot be shown by standard fonts
        Assert.False(text.Contains("/JavaScript") || text.Contains("/Launch") || text.Contains("/URI"), "no active content");
        int pages = text.Split("/Type /Page ").Length - 1;
        Assert.True(pages >= 3, "300+ rows must flow onto several pages, got " + pages);
    }

    [Fact]
    public void CsvReportIsSafeAndComplete()
    {
        string path = Path.Combine(_t.Path, "report.csv");
        ReportWriter.Write(Sample(), path);
        byte[] raw = File.ReadAllBytes(path);
        Assert.True(raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF, "UTF-8 BOM for Excel");
        var lines = File.ReadAllLines(path, Encoding.UTF8);
        Assert.Equal(1 + 304, lines.Length);
        Assert.StartsWith("path,name,type,size_bytes", lines[0]);
        Assert.Contains(lines, l => l.Contains("'=HYPERLINK(evil).xlsx"));             // formula injection neutralised
        Assert.Contains(lines, l => l.Contains("\"Résumé, \"\"draft\"\".docx\""));      // quoting
        Assert.Contains(lines, l => l.Contains("日本語.txt"));                           // full Unicode kept in CSV
        Assert.Equal("-5", ReportWriter.Cell("-5"));                                     // plain numbers untouched
        Assert.Equal("'-cmd", ReportWriter.Cell("-cmd"));
    }

    [Fact]
    public void ScanReportExportFromResultsScreenUsesTheFilteredList()
    {
        _h.Main.Session.Results.Add(Item(1, "a.pdf", 50_000));
        _h.Main.Session.Results.Add(Item(2, "b.pdf", 5_000_000));
        _h.Main.Navigate("Results");
        var vm = _h.Main.Results;
        vm.ResetFilters();
        vm.SizeFilter = "Under 100 KB";
        Assert.Single(vm.Items);
        _h.Dialogs.Report = Path.Combine(_t.Path, "scan.csv");
        vm.ExportReportCommand.Execute(null);
        var lines = File.ReadAllLines(_h.Dialogs.Report);
        Assert.Equal(2, lines.Length);
        Assert.Contains("a.pdf", lines[1]);
        Assert.Contains("scan.csv", _h.Main.Session.Status);
    }

    [Fact]
    public void RecoveryReportListsEveryJobWithHashAndStatus()
    {
        var jobs = new List<RecoveryJob>
        {
            new() { DisplayName = "a.pdf", RelativePath = "Docs\\a.pdf", Size = 10, State = JobState.Done,
                    Result = new RecoverResult { Ok = true, Bytes = 10, Sha256 = new string('a', 64), HashVerified = true, Status = RecoveryStatuses.Verified, Path = "F:\\r\\a.pdf" } },
            new() { DisplayName = "b.docx", RelativePath = "b.docx", Size = 20, State = JobState.Failed, Message = "Zero-filled (TRIM): no data",
                    Result = new RecoverResult { Ok = false, Status = RecoveryStatuses.ZeroFilled } },
        };
        var t = ReportBuilders.Recovery(jobs, "disk", "F:\\r");
        string csv = ReportWriter.ToCsv(t);
        Assert.Contains(new string('a', 64), csv);
        Assert.Contains("Zero-filled (TRIM)", csv);
        string pdf = Path.Combine(_t.Path, "rec.pdf");
        ReportWriter.WritePdf(t, pdf);
        Assert.Equal("StructureValid", RecoveryEngine.ValidateFile(pdf).Verification);
    }

    // ------------------------------------------------------------ filters

    [Fact]
    public void SizeDateAndExtensionFilters()
    {
        var now = DateTimeOffset.Now;
        long recent = now.AddDays(-2).ToUnixTimeSeconds(), old = now.AddYears(-3).ToUnixTimeSeconds();
        Assert.True(ScanResultsViewModel.SizeMatches("Under 100 KB", 1000));
        Assert.False(ScanResultsViewModel.SizeMatches("Under 100 KB", 200_000));
        Assert.True(ScanResultsViewModel.SizeMatches("Over 1 GB", 2UL << 30));
        Assert.True(ScanResultsViewModel.SizeMatches("Empty (0 bytes)", 0));
        Assert.True(ScanResultsViewModel.DateMatches("Last 7 days", recent, now));
        Assert.False(ScanResultsViewModel.DateMatches("Last 7 days", old, now));
        Assert.True(ScanResultsViewModel.DateMatches("Older than 1 year", old, now));
        Assert.True(ScanResultsViewModel.DateMatches("Unknown date", 0, now));
        Assert.False(ScanResultsViewModel.DateMatches("Last 30 days", 0, now));

        var r = Item(1, "Budget 2024.XLSX", 10);
        Assert.True(ScanResultsViewModel.SearchMatches(".xlsx", r));
        Assert.True(ScanResultsViewModel.SearchMatches("*.xlsx", r));
        Assert.False(ScanResultsViewModel.SearchMatches(".pdf", r));
        Assert.True(ScanResultsViewModel.SearchMatches("docs\\budget", r)); // folder search
        Assert.True(ScanResultsViewModel.SearchMatches("2024", r));
    }

    [Fact]
    public void FiltersAreSavedAndRestoredAtNextStart()
    {
        _h.Main.Navigate("Results");
        var vm = _h.Main.Results;
        vm.SizeFilter = "10 MB - 1 GB";
        vm.DateFilter = "Last 30 days";
        vm.StatusFilter = RecoveryStatuses.Display(RecoveryStatuses.Partial);
        vm.SearchText = ".docx";
        vm.HideUnrecoverable = true;
        _h.Main.Services.SaveState();

        // A fresh start reads the same state file.
        var store = new JsonStore<AppState>(_h.Main.Services.Paths.State);
        var f = store.Load().ResultFilters;
        Assert.Equal("10 MB - 1 GB", f.Size);
        Assert.Equal("Last 30 days", f.Date);
        Assert.Equal(".docx", f.SearchText);
        Assert.True(f.HideUnrecoverable);
        using var h2 = new AppHarness(_h.Main.Services.Paths.Root);
        var vm2 = h2.Main.Results;
        Assert.Equal("10 MB - 1 GB", vm2.SizeFilter);
        Assert.Equal("Last 30 days", vm2.DateFilter);
        Assert.Equal(".docx", vm2.SearchText);
        Assert.Equal(RecoveryStatuses.Display(RecoveryStatuses.Partial), vm2.StatusFilter);
        vm2.ResetFilters();
        Assert.Equal("Any size", vm2.SizeFilter);
        Assert.Equal("none (all files)", vm2.FilterDescription);
    }

    // ------------------------------------------------------------ diagnostics

    [Fact]
    public void DiagnosticLogCrashReportAndTroubleshootingPackage()
    {
        var paths = _h.Main.Services.Paths;
        var log = _h.Main.Services.Log;
        log.Info("hello from test");
        log.Error("something failed", new InvalidOperationException("boom"));
        string tail = log.Tail();
        Assert.Contains("hello from test", tail);
        Assert.Contains("boom", tail);
        Assert.DoesNotContain("\n", tail.Split(Environment.NewLine)[0]);

        string? crash = CrashReporter.Write(paths.Logs, new ApplicationException("crash test"), RecoveryEngine.Version, log);
        Assert.NotNull(crash);
        string c = File.ReadAllText(crash!);
        Assert.Contains("crash test", c);
        Assert.Contains("App version", c);
        Assert.Contains("ARSH Recovery Engine", c);

        string zip = Path.Combine(_t.Path, "support.zip");
        _h.Main.Services.SaveState();
        var files = TroubleshootingPackage.Create(paths, zip, RecoveryEngine.Version, new Dictionary<string, string> { ["disks.txt"] = "x" });
        using var za = ZipFile.OpenRead(zip);
        var names = za.Entries.Select(e => e.FullName).ToList();
        Assert.Contains("system.txt", names);
        Assert.Contains("disks.txt", names);
        Assert.Contains(names, n => n.StartsWith("logs/arsh_"));
        Assert.Contains(names, n => n.StartsWith("logs/crash_"));
        Assert.DoesNotContain(names, n => n.EndsWith(".db") || n.EndsWith(".sqlite"));
        Assert.False(File.Exists(zip + ".tmp"));
    }

    [Fact]
    public void AboutScreenExportsTroubleshootingPackageAndErrorsAreLogged()
    {
        _h.Main.Navigate("About");
        var about = (AboutViewModel)_h.Main.CurrentPage;
        Assert.Contains("App version", about.SystemInfo);
        _h.Dialogs.Zip = Path.Combine(_t.Path, "pkg.zip");
        about.ExportTroubleshootingCommand.Execute(null);
        Assert.True(File.Exists(_h.Dialogs.Zip));
        Assert.Contains("no recovered or scanned file data", about.DiagnosticsMessage);
        Assert.Contains("troubleshooting package exported", _h.Main.Services.Log.Tail());
    }
}
