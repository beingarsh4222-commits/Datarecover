using ArshRecovery.Core.Interop;
using ArshRecovery.Core.Models;
using ArshRecovery.Core.Services;
using Xunit;

namespace ArshRecovery.Tests;

/// <summary>Phase 2: NTFS compression, alternate data streams, FAT12/16 and Lost Partition Scan through the app layer.</summary>
public class Phase2Tests : IDisposable
{
    private readonly TempDir _t = new();
    private readonly AppHarness _h = new();
    public void Dispose() { _h.Dispose(); _t.Dispose(); }

    [Fact]
    public void CompressedFilesAndStreamsAreRecoveredByteExact()
    {
        string img = Fixtures.Materialize("ntfs_adv.afx", _t.Path);
        using var src = DiskSource.Open(img, false);
        var items = new List<FsItem>();
        using var scan = src.QuickScan(0, 0, true, true, null, items.Add, CancellationToken.None);
        string outDir = _t.Sub("out");
        foreach (var kind in new[] { "file", "stream" })
            foreach (var row in Fixtures.Manifest("ntfs_adv.afx", kind).Where(r => r[3] == "1"))
            {
                var item = items.Single(i => i.Path == row[2] && !i.IsDir);
                Assert.Equal(kind == "stream", item.Stream);
                var r = scan.Recover(item.Index, outDir, RecoveryQueue.BuildRelativePath(item.Path, false), null, CancellationToken.None);
                Assert.True(r.Ok, r.Error);
                Assert.Equal(row[5], r.Sha256);
                Assert.False(Path.GetFileName(r.Path).Contains(':'), r.Path);
            }
        var report = items.Single(i => i.Path == "\\Comp\\report.txt");
        Assert.Equal(65536u, report.CompressionUnit);
        Assert.Equal(RecoveryStatuses.Verified, scan.Verify(report.Index, deep: true).Status);
    }

    [Theory]
    [InlineData("fat16.afx", "FAT16")]
    [InlineData("fat12.afx", "FAT12")]
    public void Fat12And16VolumesScanAndRecover(string fixture, string fs)
    {
        string img = Fixtures.Materialize(fixture, _t.Path);
        using var src = DiskSource.Open(img, false);
        var items = new List<FsItem>();
        using var scan = src.QuickScan(0, 0, false, true, null, items.Add, CancellationToken.None);
        Assert.Equal(fs, scan.Summary.Fs);
        var live = Fixtures.Manifest(fixture, "file").First(r => r[3] == "0");
        var it = items.Single(i => i.Path == live[2] && !i.Deleted);
        var r = scan.Recover(it.Index, _t.Sub("o" + fs), null, null, CancellationToken.None);
        Assert.True(r.Ok, r.Error);
        Assert.Equal(live[5], r.Sha256);
        // FAT loses the first letter of a deleted 8.3-only name ("_ig.bin").
        Assert.Contains(items, i => i.Deleted && i.Path.EndsWith("ig.bin", StringComparison.OrdinalIgnoreCase));
    }

    [Fact]
    public void LostPartitionScanFindsVolumesMissingFromTheTable()
    {
        string img = Fixtures.Materialize("lost_disk.afx", _t.Path);
        using var src = DiskSource.Open(img, false);
        Assert.Single(src.Info.Partitions);
        var res = src.FindLostPartitions(0, 0, null, CancellationToken.None);
        Assert.False(res.Cancelled);
        foreach (var row in Fixtures.Manifest("lost_disk.afx", "lostpart"))
        {
            var p = res.Partitions.Single(x => x.Offset == ulong.Parse(row[2]));
            Assert.Equal(row[4], p.Fs);
            Assert.Equal(row[6] == "1", p.InTable);
        }
        // A lost NTFS volume opens with Quick Scan through its partition entry.
        var ntfs = res.Partitions.Single(p => p.Fs == "NTFS");
        var part = ntfs.ToPartition(100);
        var items = new List<FsItem>();
        using var scan = src.QuickScan(part.Offset, part.Length, true, false, null, items.Add, CancellationToken.None);
        Assert.Equal("NTFS", scan.Summary.Fs);
        Assert.Contains(items, i => i.Path == "\\Docs\\Quarterly report.pdf");
    }

    [Fact]
    public void LostPartitionScanCanBeCancelled()
    {
        string img = Fixtures.Materialize("lost_disk.afx", _t.Path);
        using var src = DiskSource.Open(img, false);
        using var cts = new CancellationTokenSource();
        cts.Cancel();
        Assert.ThrowsAny<OperationCanceledException>(() => src.FindLostPartitions(0, 0, null, cts.Token));
    }

    [Fact]
    public async Task QuickScanScreenAddsLostPartitionsToItsList()
    {
        string img = Fixtures.Materialize("lost_disk.afx", _t.Path);
        _h.Main.Session.OpenSource(img, null, false);
        _h.Main.Navigate("QuickScan");
        var qs = _h.Main.QuickScan;
        Assert.Single(qs.Partitions);
        await qs.FindLostAsync(CancellationToken.None);
        Assert.True(qs.LostPartitions.Count == 3, string.Join(" | ", qs.LostPartitions.Select(p => $"{p.Fs}@{p.Offset} len {p.Length} {p.FoundBy} intable={p.InTable} {p.Evidence}")));
        Assert.Equal(3, qs.Partitions.Count); // the listed FAT16 + the two lost volumes
        Assert.Contains(qs.Partitions, p => p.Scheme == "LOST" && p.Fs == "exFAT");
        // Going away and back keeps the list.
        _h.Main.Navigate("Dashboard");
        _h.Main.Navigate("QuickScan");
        Assert.Equal(3, qs.Partitions.Count);
    }
}
