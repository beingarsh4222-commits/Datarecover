using ArshRecovery.Core.Interop;
using ArshRecovery.Core.Models;
using ArshRecovery.Presentation.ViewModels;
using Xunit;

namespace ArshRecovery.Tests;

/// <summary>Phase 5: ext4, HFS+ through the app layer; APFS/ReFS explained, not mis-scanned.</summary>
public class Phase5Tests : IDisposable
{
    private readonly TempDir _t = new();
    public void Dispose() => _t.Dispose();

    [Theory]
    [InlineData("ext4.afx", "ext4")]
    [InlineData("hfsplus.afx", "HFS+")]
    public void QuickScanRecoversLiveAndDeletedFilesByteExact(string fixture, string fs)
    {
        string img = Fixtures.Materialize(fixture, _t.Path);
        using var src = DiskSource.Open(img, false);
        Assert.Equal(fs, src.Info.Partitions.Single().Fs);
        var items = new List<FsItem>();
        using var scan = src.QuickScan(0, 0, false, true, null, items.Add, CancellationToken.None);
        Assert.Equal(fs, scan.Summary.Fs);
        string outDir = _t.Sub("out_" + fs.Replace("+", "p"));
        int recovered = 0;
        foreach (var row in Fixtures.Manifest(fixture, "file"))
        {
            var it = items.FirstOrDefault(i => i.Path == row[2] && !i.IsDir && i.Deleted == (row[3] == "1"));
            if (it is null) { Assert.Equal("1", row[3]); continue; } // only deleted files may be missing (HFS+ record overwritten)
            if (it.SizeUnknown) { Assert.Equal(RecoveryStatuses.MetadataOnly, scan.Verify(it.Index, true).Status); continue; }
            var r = scan.Recover(it.Index, outDir, null, null, CancellationToken.None);
            Assert.True(r.Ok, row[2] + ": " + r.Error);
            Assert.Equal(row[5], r.Sha256);
            ++recovered;
        }
        Assert.True(recovered >= 6, $"{fs}: {recovered} recovered");
    }

    [Fact]
    public void NameOnlyFilesShowUnknownSizeAndCannotBeTicked()
    {
        var r = new ResultItem(new FsItem { Name = "big.bin", Path = "\\big.bin", Deleted = true, SizeUnknown = true, Status = RecoveryStatuses.MetadataOnly, Verification = "Unreadable" });
        Assert.Equal("unknown", r.SizeText);
        r.IsSelected = true;
        Assert.False(r.IsSelected);
    }

    [Fact]
    public void ApfsQuickScanExplainsInsteadOfFailingSilently()
    {
        // Minimal APFS container superblock with a valid Fletcher-64 checksum.
        var img = new byte[64 * 4096];
        BitConverter.GetBytes(1UL).CopyTo(img, 8);
        BitConverter.GetBytes(0x80000001u).CopyTo(img, 24);
        "NXSB"u8.ToArray().CopyTo(img, 32);
        BitConverter.GetBytes(4096u).CopyTo(img, 36);
        BitConverter.GetBytes(64UL).CopyTo(img, 40);
        ulong s1 = 0, s2 = 0, mod = 0xFFFFFFFF;
        for (int i = 8; i < 4096; i += 4) { s1 = (s1 + BitConverter.ToUInt32(img, i)) % mod; s2 = (s2 + s1) % mod; }
        ulong c1 = mod - ((s1 + s2) % mod), c2 = mod - ((s1 + c1) % mod);
        BitConverter.GetBytes((c2 << 32) | c1).CopyTo(img, 0);
        string path = Path.Combine(_t.Path, "apfs.img");
        File.WriteAllBytes(path, img);
        using var src = DiskSource.Open(path, false);
        Assert.Equal("APFS", src.Info.Partitions.Single().Fs);
        var ex = Assert.ThrowsAny<EngineException>(() => src.QuickScan(0, 0, true, false, null, _ => { }, CancellationToken.None));
        Assert.Contains("APFS container", ex.Message);
        Assert.Contains("Deep Scan", ex.Message);
    }
}
