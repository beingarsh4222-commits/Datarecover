using ArshRecovery.Core.Data;
using ArshRecovery.Core.Interop;
using ArshRecovery.Core.Models;
using ArshRecovery.Core.Services;
using Xunit;

namespace ArshRecovery.Tests;

/// <summary>End-to-end tests through P/Invoke into the real native engine.</summary>
public class EngineInteropTests : IDisposable
{
    private readonly TempDir _t = new();
    public void Dispose() => _t.Dispose();

    [Fact]
    public void EngineLoadsAndReportsVersion() => Assert.StartsWith("ARSH Recovery Engine", RecoveryEngine.Version);

    [Fact]
    public void RawDiskWithoutConsentIsRefused()
    {
        string raw = OperatingSystem.IsWindows() ? "\\\\.\\PhysicalDrive0" : "/dev/null";
        Assert.Throws<ConsentRequiredException>(() => DiskSource.Open(raw, userConsented: false));
    }

    [Fact]
    public void ListDisksDoesNotThrow() => Assert.NotNull(RecoveryEngine.ListDisks());

    [Fact]
    public void SourceInfoReportsGptPartitions()
    {
        string img = Fixtures.Materialize("gpt_disk.afx", _t.Path);
        using var src = DiskSource.Open(img, false);
        Assert.Equal(2, src.Info.Partitions.Count);
        Assert.Equal("FAT32", src.Info.Partitions[0].Fs);
        Assert.Equal("exFAT", src.Info.Partitions[1].Fs);
        Assert.True(src.Info.Partitions[0].Aligned4k);
        Assert.Equal(512u, src.Info.LogicalSector);
    }

    [Fact]
    public void QuickScanFindsAndRecoversDeletedFilesByteExact()
    {
        string img = Fixtures.Materialize("mbr_disk.afx", _t.Path);
        using var src = DiskSource.Open(img, false);
        var part = src.Info.Partitions.Single();
        var items = new List<FsItem>();
        using var scan = src.QuickScan(part.Offset, part.Length, deletedOnly: true, quickVerify: true, null, items.Add, CancellationToken.None);
        Assert.Equal("NTFS", scan.Summary.Fs);
        Assert.All(items, i => Assert.True(i.Deleted));
        string outDir = _t.Sub("out");
        int recovered = 0;
        foreach (var row in Fixtures.Manifest("ntfs.afx", "file").Where(r => r[3] == "1"))
        {
            var item = items.Single(i => i.Path == row[2] && !i.IsDir);
            var r = scan.Recover(item.Index, outDir, null, null, CancellationToken.None);
            Assert.True(r.Ok, r.Error);
            Assert.True(r.HashVerified);
            Assert.Equal(row[5], r.Sha256);
            Assert.Equal(row[5], Fixtures.Sha256(r.Path));
            ++recovered;
        }
        Assert.Equal(7, recovered);
    }

    [Fact]
    public void VerificationDetectsTrimmedData()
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
        // Simulate TRIM on the deleted file's clusters.
        using (var fs = new FileStream(img, FileMode.Open, FileAccess.Write))
        {
            fs.Position = (long)off;
            fs.Write(new byte[len]);
        }
        using var src2 = DiskSource.Open(img, false);
        var items2 = new List<FsItem>();
        using var scan2 = src2.QuickScan(0, 0, true, true, null, items2.Add, CancellationToken.None);
        var b = items2.Single(i => i.Path == "\\big.bin");
        Assert.Equal("Zeroed", b.Verification);
        Assert.False(Core.Formatting.IsRecoverable(b.Verification));
    }

    [Fact]
    public void DeepScanCarvesAndRecoversWithVerification()
    {
        string img = Fixtures.Materialize("carve.afx", _t.Path);
        using var src = DiskSource.Open(img, false);
        var found = new List<CarvedItem>();
        var summary = src.DeepScan(new DeepScanOptions { Types = ["jpg", "pdf", "docx", "mp4"] }, null, found.Add, CancellationToken.None);
        Assert.False(summary.Cancelled);
        Assert.Contains(found, c => c.Type == "docx" && c.Verification == "StructureValid");
        Assert.Contains(found, c => c.Type == "jpg" && c.Fragmented);
        Assert.DoesNotContain(found, c => c.Type == "png");
        string outDir = _t.Sub("carved");
        foreach (var c in found.Where(c => !c.Fragmented))
        {
            var r = src.RecoverCarved(c, outDir, RecoveryQueue.CarvedFileName(c), null, CancellationToken.None);
            Assert.True(r.Ok, r.Error);
            Assert.Equal(c.Sha256, r.Sha256);
            Assert.Equal("StructureValid", r.Verification);
        }
    }

    [Fact]
    public void DeepScanCancellationReturnsResumeOffset()
    {
        string img = Fixtures.Materialize("carve.afx", _t.Path);
        using var src = DiskSource.Open(img, false);
        using var cts = new CancellationTokenSource();
        cts.Cancel();
        var s = src.DeepScan(new DeepScanOptions(), null, null, cts.Token);
        Assert.True(s.Cancelled);
        Assert.True(s.NextOffset < src.Info.Size);
    }

    [Fact]
    public void ImagingProducesVerifiedImage()
    {
        string img = Fixtures.Materialize("exfat.afx", _t.Path);
        using var src = DiskSource.Open(img, false);
        string copy = Path.Combine(_t.Sub("img"), "copy.img");
        var r = src.CreateImage(copy, new ImageOptions { BlockSize = 65536 }, null, CancellationToken.None);
        Assert.Equal("completed", r.Status);
        Assert.Equal(Fixtures.Sha256(img), r.Sha256);
        var v = RecoveryEngine.VerifyImage(copy, null, CancellationToken.None);
        Assert.True(v.Ok, v.Error);
        // A second run must not overwrite the existing image.
        var again = src.CreateImage(copy, new ImageOptions { Resume = false }, null, CancellationToken.None);
        Assert.Equal("failed", again.Status);
    }

    [Fact]
    public void ValidateFileReportsStructure()
    {
        var v = RecoveryEngine.ValidateFile(Path.Combine(Fixtures.Dir, "sample.png"));
        Assert.Equal("StructureValid", v.Verification);
        Assert.Equal("png", v.Type);
    }

    [Fact]
    public void RecoveryQueueRunsVerifiesRecordsAndSkips()
    {
        string img = Fixtures.Materialize("fat32.afx", _t.Path);
        using var app = new AppDatabase(Path.Combine(_t.Path, "q.db"));
        var history = new HistoryRepository(app);
        using var src = DiskSource.Open(img, false);
        var items = new List<FsItem>();
        using var scan = src.QuickScan(0, 0, true, true, null, items.Add, CancellationToken.None);
        var files = items.Where(i => !i.IsDir).ToList();
        var jobs = files.Select(f => new RecoveryJob
        {
            DisplayName = f.Name, RelativePath = RecoveryQueue.BuildRelativePath(f.Path, true), Size = f.Size, FsItem = f,
            PreVerification = f.Verification,
        }).ToList();
        jobs.Add(new RecoveryJob { DisplayName = "trimmed", RelativePath = "trimmed.bin", Size = 10, FsItem = files[0], PreVerification = "Zeroed" });
        string dest = _t.Sub("dest");
        var q = new RecoveryQueue(history);
        var sum = q.Run(jobs, src, scan, dest, null, CancellationToken.None);
        Assert.Equal(1, sum.Skipped);
        Assert.Equal(0, sum.Failed);
        Assert.Equal(files.Count, sum.Succeeded + sum.Warnings);
        Assert.NotNull(sum.ReportPath);
        Assert.True(File.Exists(Path.Combine(dest, "Photos", "Holiday Photo 2024.jpg")));
        Assert.Equal(files.Count + 1, history.List().Count);
        // Running again never overwrites: new files get " (1)" names.
        foreach (var j in jobs) j.State = JobState.Queued;
        q.Run(jobs, src, scan, dest, null, CancellationToken.None);
        Assert.True(File.Exists(Path.Combine(dest, "Photos", "Holiday Photo 2024 (1).jpg")));
    }
}
