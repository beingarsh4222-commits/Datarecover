using ArshRecovery.Core.Interop;
using ArshRecovery.Core.Models;
using ArshRecovery.Core.Services;
using ArshRecovery.Presentation.ViewModels;
using Xunit;

namespace ArshRecovery.Tests;

/// <summary>Phase 1: evidence-based recovery statuses, measured data availability and the status filter.</summary>
public class RecoveryStatusTests : IDisposable
{
    private readonly TempDir _t = new();
    private readonly AppHarness _h = new();
    public void Dispose() { _h.Dispose(); _t.Dispose(); }

    private static ResultItem Item(int i, string name, string status, string verification = "NotChecked", ulong size = 4096) =>
        new(new FsItem
        {
            Index = (ulong)i, Name = name, Path = "\\" + name, Size = size, Deleted = true,
            Verification = verification, Status = status, Type = Path.GetExtension(name).TrimStart('.'),
        });

    // ------------------------------------------------------------ engine → app

    [Fact]
    public void QuickScanReportsStatusesAndDeepVerifyMeasuresEveryByte()
    {
        string img = Fixtures.Materialize("ntfs.afx", _t.Path);
        using var src = DiskSource.Open(img, false);
        var items = new List<FsItem>();
        using var scan = src.QuickScan(0, 0, true, true, null, items.Add, CancellationToken.None);
        var files = items.Where(i => !i.IsDir).ToList();
        Assert.NotEmpty(files);
        Assert.All(files, f => Assert.Contains(f.Status, RecoveryStatuses.All));
        // Small files are measured completely during the quick scan.
        Assert.Contains(files, f => f.Analyzed && f.Status == RecoveryStatuses.Verified);

        var pdf = files.Single(f => f.Path == "\\Docs\\Quarterly report.pdf");
        var v = scan.Verify(pdf.Index, deep: true);
        Assert.True(v.Analyzed);
        Assert.Equal(RecoveryStatuses.Verified, v.Status);
        Assert.Equal(100, v.Confidence);
        Assert.Equal(pdf.Size, v.DataBytes + v.ZeroBytes + v.SparseBytes);
        Assert.Equal(0UL, v.UnreadableBytes);
        Assert.False(string.IsNullOrEmpty(v.Basis));
    }

    [Fact]
    public void TrimmedFileIsZeroFilledAndRecoveryWritesNothing()
    {
        string img = Fixtures.Materialize("ntfs.afx", _t.Path);
        ulong off, len;
        using (var src = DiskSource.Open(img, false))
        {
            var items = new List<FsItem>();
            using var scan = src.QuickScan(0, 0, true, false, null, items.Add, CancellationToken.None);
            var big = items.Single(i => i.Path == "\\big.bin");
            off = big.Extents[0].Offset;
            len = big.Extents.Aggregate(0UL, (a, e) => a + e.Length);
        }
        using (var fs = new FileStream(img, FileMode.Open, FileAccess.Write)) { fs.Position = (long)off; fs.Write(new byte[len]); }

        using var src2 = DiskSource.Open(img, false);
        var items2 = new List<FsItem>();
        using var scan2 = src2.QuickScan(0, 0, true, true, null, items2.Add, CancellationToken.None);
        var b = items2.Single(i => i.Path == "\\big.bin");
        Assert.Equal(RecoveryStatuses.ZeroFilled, b.Status);

        var v = scan2.Verify(b.Index, deep: true);
        Assert.Equal(RecoveryStatuses.ZeroFilled, v.Status);
        Assert.Equal(0UL, v.DataBytes);
        Assert.Equal(b.Size, v.ZeroBytes);

        string outDir = _t.Sub("out");
        var r = scan2.Recover(b.Index, outDir, null, null, CancellationToken.None);
        Assert.False(r.Ok);
        Assert.Equal(RecoveryStatuses.ZeroFilled, r.Status);
        Assert.Empty(Directory.GetFiles(outDir, "*", SearchOption.AllDirectories));
    }

    [Fact]
    public void CarvedItemsCarryStatuses()
    {
        string img = Fixtures.Materialize("carve.afx", _t.Path);
        using var src = DiskSource.Open(img, false);
        var found = new List<CarvedItem>();
        src.DeepScan(new DeepScanOptions { Types = ["jpg", "pdf", "docx", "mp4"] }, null, found.Add, CancellationToken.None);
        Assert.Contains(found, c => c.Type == "docx" && c.Status == RecoveryStatuses.Verified && c.StatusConfidence == 100);
        Assert.All(found.Where(c => c.Fragmented), c => Assert.NotEqual(RecoveryStatuses.Verified, c.Status));
    }

    // ------------------------------------------------------------ view models

    [Fact]
    public void OnlyVerifiedPartialAndUnanalyzedFilesCanBeTicked()
    {
        var ok = Item(1, "a.pdf", RecoveryStatuses.Verified, "StructureValid");
        var part = Item(2, "b.txt", RecoveryStatuses.Partial, "Mismatch"); // zeros made the type check fail
        var notYet = Item(3, "c.jpg", RecoveryStatuses.NotAnalyzed, "HeaderValid");
        var corrupt = Item(4, "d.docx", RecoveryStatuses.Corrupted, "Corrupted");
        var zero = Item(5, "e.xlsx", RecoveryStatuses.ZeroFilled, "Zeroed");
        var meta = Item(6, "f.png", RecoveryStatuses.MetadataOnly, "Unreadable");
        var gone = Item(7, "g.bin", RecoveryStatuses.Unrecoverable, "Unsupported");
        foreach (var r in new[] { ok, part, notYet, corrupt, zero, meta, gone }) r.IsSelected = true;
        Assert.True(ok.IsSelected && part.IsSelected && notYet.IsSelected);
        Assert.False(corrupt.IsSelected || zero.IsSelected || meta.IsSelected || gone.IsSelected);
        Assert.Contains("Zero-filled", zero.SelectionHint);
    }

    [Fact]
    public void DeepVerificationUpdatesStatusAvailabilityAndUnticks()
    {
        var r = Item(1, "photo.jpg", RecoveryStatuses.NotAnalyzed, "HeaderValid", 8192);
        r.IsSelected = true;
        Assert.Equal("not measured", r.DataAvailableText);
        Assert.Equal("not measured", r.ConfidenceText);
        r.ApplyVerification(new VerifyResult
        {
            Verification = "Zeroed", Status = RecoveryStatuses.ZeroFilled, Analyzed = true, Confidence = 0,
            DataBytes = 0, ZeroBytes = 8192, ZeroRegions = 1, FirstZeroOffset = 0, Basis = "all zeros",
        });
        Assert.False(r.IsSelected);
        Assert.False(r.IsRecoverable);
        Assert.Equal("Zero-filled (TRIM)", r.RecoveryStatusText);
        Assert.StartsWith("0%", r.DataAvailableText);

        var p = Item(2, "notes.txt", RecoveryStatuses.NotAnalyzed, "NoValidator", 8192);
        p.ApplyVerification(new VerifyResult
        {
            Verification = "NoValidator", Status = RecoveryStatuses.Partial, Analyzed = true, Confidence = 45,
            DataBytes = 6144, ZeroBytes = 2048, ZeroRegions = 1, FirstZeroOffset = 4096,
        });
        Assert.True(p.IsRecoverable);
        Assert.StartsWith("75%", p.DataAvailableText);
        Assert.Equal("45 %", p.ConfidenceText);
        Assert.Contains("first at offset 4,096", p.Availability!.ZeroText);
    }

    [Fact]
    public void StatusFilterShowsOnlyMatchingFilesAndKeepsTicks()
    {
        var ok = Item(1, "a.pdf", RecoveryStatuses.Verified, "StructureValid");
        var part = Item(2, "b.txt", RecoveryStatuses.Partial, "NoValidator");
        var zero = Item(3, "c.docx", RecoveryStatuses.ZeroFilled, "Zeroed");
        foreach (var i in new[] { ok, part, zero }) _h.Main.Session.Results.Add(i);
        _h.Main.Navigate("Results");
        var vm = _h.Main.Results;
        ok.IsSelected = true;

        Assert.Equal(ScanResultsViewModel.AllStatuses, ScanResultsViewModel.StatusFilters[0]);
        Assert.Equal(RecoveryStatuses.All.Length + 1, ScanResultsViewModel.StatusFilters.Length);

        vm.StatusFilter = RecoveryStatuses.Display(RecoveryStatuses.ZeroFilled);
        Assert.Equal([zero], vm.Items);
        Assert.Contains("1 hidden by filters", vm.Summary);
        vm.StatusFilter = RecoveryStatuses.Display(RecoveryStatuses.Partial);
        Assert.Equal([part], vm.Items);
        vm.StatusFilter = ScanResultsViewModel.AllStatuses;
        Assert.Equal(3, vm.Items.Count);
        Assert.True(ok.IsSelected);
    }

    [Fact]
    public void QueueSkipsFilesWhoseStatusForbidsRecovery()
    {
        var job = new RecoveryJob
        {
            DisplayName = "x.docx", RelativePath = "x.docx", Size = 10, PreVerification = "StructureValid",
            PreStatus = RecoveryStatuses.ZeroFilled,
        };
        Assert.False(RecoveryStatuses.AllowsRecovery(job.PreStatus, job.PreVerification));
        Assert.True(RecoveryStatuses.AllowsRecovery(RecoveryStatuses.Partial, "Mismatch"));
        Assert.False(RecoveryStatuses.AllowsRecovery(RecoveryStatuses.NotAnalyzed, "Zeroed"));
        Assert.True(RecoveryStatuses.AllowsRecovery(RecoveryStatuses.NotAnalyzed, "HeaderValid"));
    }

    [Fact]
    public void OldSavedResultsWithoutStatusStillBehaveAsBefore()
    {
        // Sessions saved before statuses existed deserialize with the default status.
        var c = System.Text.Json.JsonSerializer.Deserialize<CarvedItem>(
            "{\"id\":1,\"type\":\"jpg\",\"verification\":\"StructureValid\",\"confidence\":92}", EngineJson.Options)!;
        var r = new ResultItem(c);
        Assert.Equal(RecoveryStatuses.NotAnalyzed, r.RecoveryStatus);
        Assert.Equal(92, r.Confidence);
        Assert.True(r.IsRecoverable);
    }
}
