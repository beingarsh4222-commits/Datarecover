using ArshRecovery.Core;
using ArshRecovery.Core.Data;
using ArshRecovery.Core.Models;
using ArshRecovery.Core.Services;
using Xunit;

namespace ArshRecovery.Tests;

public class FormattingTests
{
    [Theory]
    [InlineData(0UL, "0 B")]
    [InlineData(1023UL, "1023 B")]
    [InlineData(1536UL, "1.50 KB")]
    [InlineData(1073741824UL, "1.00 GB")]
    public void BytesFormatting(ulong v, string expected) => Assert.Equal(expected, Formatting.Bytes(v));

    [Fact]
    public void OnlyMeaningfulVerdictsAreRecoverable()
    {
        Assert.True(Formatting.IsRecoverable("StructureValid"));
        Assert.True(Formatting.IsRecoverable("Truncated"));
        Assert.False(Formatting.IsRecoverable("Zeroed"));
        Assert.False(Formatting.IsRecoverable("Mismatch"));
        Assert.False(Formatting.IsRecoverable("Unsupported"));
        Assert.Contains("TRIM", Formatting.VerificationText("Zeroed"));
        Assert.Contains("TRIM", Formatting.SsdWarning);
        Assert.Contains("garbage collection", Formatting.SsdWarning);
    }
}

public class DestinationValidatorTests
{
    private sealed class Probe : IDriveProbe
    {
        public string Root = "E:\\";
        public long Free = 100L << 30;
        public bool Writable = true, Exists = true;
        public bool DirectoryExists(string p) => Exists;
        public string? VolumeRoot(string p) => Root;
        public long AvailableFreeSpace(string p) => Free;
        public bool CanWrite(string d) => Writable;
    }

    private static string Dest => OperatingSystem.IsWindows() ? "E:\\Recovered" : "/mnt/e/Recovered";

    [Fact]
    public void RejectsDestinationOnSourceDisk()
    {
        var p = new Probe { Root = OperatingSystem.IsWindows() ? "E:\\" : "/mnt/e/" };
        var r = new DestinationValidator(p).Validate(Dest, [OperatingSystem.IsWindows() ? "E:\\" : "/mnt/e/"], null, 1000);
        Assert.Equal(DestinationStatus.SameDisk, r.Status);
        Assert.False(r.IsOk);
    }

    [Fact]
    public void AcceptsDifferentDiskWithSpace()
    {
        var p = new Probe { Root = OperatingSystem.IsWindows() ? "F:\\" : "/mnt/f/" };
        string dest = OperatingSystem.IsWindows() ? "F:\\Recovered" : "/mnt/f/Recovered";
        var r = new DestinationValidator(p).Validate(dest, [OperatingSystem.IsWindows() ? "E:\\" : "/mnt/e/"], null, 1000);
        Assert.Equal(DestinationStatus.Ok, r.Status);
    }

    [Fact]
    public void RejectsMissingEmptyUnwritableAndFull()
    {
        var v = new DestinationValidator(new Probe { Exists = false });
        Assert.Equal(DestinationStatus.Empty, v.Validate("", [], null, 0).Status);
        Assert.Equal(DestinationStatus.NotFound, v.Validate(Dest, [], null, 0).Status);
        Assert.Equal(DestinationStatus.NotWritable, new DestinationValidator(new Probe { Root = "Z:\\", Writable = false }).Validate(Dest, [], null, 0).Status);
        Assert.Equal(DestinationStatus.InsufficientSpace, new DestinationValidator(new Probe { Root = "Z:\\", Free = 10 << 20 }).Validate(Dest, [], null, 1UL << 30).Status);
    }

    [Fact]
    public void RealProbeAcceptsTempFolder()
    {
        using var t = new TempDir();
        var r = new DestinationValidator(new SystemDriveProbe()).Validate(t.Path, [], null, 1024);
        Assert.Equal(DestinationStatus.Ok, r.Status);
        Assert.Empty(Directory.GetFiles(t.Path)); // the write probe leaves nothing behind
    }
}

public class RecoveryPathTests
{
    [Fact]
    public void RelativePathsAreSanitizedAndCannotEscape()
    {
        string p = RecoveryQueue.BuildRelativePath("\\Docs\\..\\a:b?.txt", true);
        Assert.DoesNotContain("..", p);
        Assert.EndsWith("a_b_.txt", p);
        Assert.Equal("CON.txt".Length + 1, RecoveryQueue.SanitizeComponent("CON.txt").Length);
        Assert.StartsWith("_", RecoveryQueue.SanitizeComponent("com1"));
        Assert.Equal("report.pdf", RecoveryQueue.BuildRelativePath("\\Docs\\report.pdf", false));
        Assert.Equal(Path.Combine("Docs", "report.pdf"), RecoveryQueue.BuildRelativePath("\\Docs\\report.pdf", true));
    }

    [Fact]
    public void CarvedNamesAreUniqueByOffset()
    {
        var a = new CarvedItem { Id = 1, Offset = 0x1000, Type = "jpg" };
        var b = new CarvedItem { Id = 2, Offset = 0x2000, Type = "jpg" };
        Assert.NotEqual(RecoveryQueue.CarvedFileName(a), RecoveryQueue.CarvedFileName(b));
        Assert.EndsWith(".jpg", RecoveryQueue.CarvedFileName(a));
    }
}

public class StorageTests
{
    [Fact]
    public void HistoryPersistsAcrossReopenAndSearches()
    {
        using var t = new TempDir();
        string db = Path.Combine(t.Path, "h.db");
        using (var app = new AppDatabase(db))
        {
            var repo = new HistoryRepository(app);
            repo.Add(new HistoryEntry { TimestampUtc = DateTime.UtcNow, ItemName = "photo \"1\".jpg", ItemPath = "\\P\\photo.jpg", Success = true, Size = 10, Sha256 = "ab" });
            repo.Add(new HistoryEntry { TimestampUtc = DateTime.UtcNow, ItemName = "doc.pdf", Success = false, Error = "read error" });
        }
        using (var app = new AppDatabase(db))
        {
            var repo = new HistoryRepository(app);
            var all = repo.List();
            Assert.Equal(2, all.Count);
            Assert.Equal("doc.pdf", all[0].ItemName); // newest first
            Assert.Single(repo.List(search: "photo"));
            string csv = HistoryRepository.ToCsv(all);
            Assert.Contains("\"photo \"\"1\"\".jpg\"", csv);
            repo.Clear();
            Assert.Empty(repo.List());
        }
    }

    [Fact]
    public void DeepScanSessionsCheckpointAndResume()
    {
        using var t = new TempDir();
        using var app = new AppDatabase(Path.Combine(t.Path, "d.db"));
        var repo = new DeepScanRepository(app);
        var s = repo.Create("/disk.img", 0, 1 << 20, "jpg,png", false);
        repo.AddItem(s.Id, new CarvedItem { Offset = 4096, Length = 100, Type = "jpg", Confidence = 90, Verification = "StructureValid" });
        repo.AddItem(s.Id, new CarvedItem { Offset = 4096, Length = 100, Type = "jpg" }); // same offset replaces
        repo.AddItem(s.Id, new CarvedItem { Offset = 8192, Length = 50, Type = "png", Fragmented = true });
        repo.Checkpoint(s.Id, 65536, "running");
        repo.MarkRunningAsInterrupted();
        var resumable = Assert.Single(repo.Resumable("/disk.img"));
        Assert.Equal("interrupted", resumable.Status);
        Assert.Equal(65536UL, resumable.NextOffset);
        Assert.Equal(2, resumable.Found);
        var items = repo.Items(s.Id);
        Assert.Equal(2, items.Count);
        Assert.True(items[1].Fragmented);
        repo.Checkpoint(s.Id, 1 << 20, "completed");
        Assert.Empty(repo.Resumable());
        repo.Delete(s.Id);
        Assert.Empty(repo.Items(s.Id));
    }

    [Fact]
    public void JsonStoreRoundTripsAndSurvivesCorruption()
    {
        using var t = new TempDir();
        string p = Path.Combine(t.Path, "settings.json");
        var store = new JsonStore<AppSettings>(p);
        var s = store.Load();
        s.DefaultDestination = "D:\\Recovered";
        s.DeepScanTypes = ["png"];
        store.Save(s);
        Assert.Equal("D:\\Recovered", store.Load().DefaultDestination);
        File.WriteAllText(p, "{ this is not json");
        var fallback = store.Load();
        Assert.Equal("", fallback.DefaultDestination);
        Assert.True(File.Exists(p + ".corrupt"));
    }
}

public class PreviewTests
{
    [Fact]
    public void HexDumpAndSafeText()
    {
        var bytes = System.Text.Encoding.ASCII.GetBytes("AB\u0001\u0007C\nD");
        string hex = Core.Services.PreviewService.HexDump(bytes, 1024);
        Assert.StartsWith("00000000  41 42 01 07", hex);
        string txt = Core.Services.PreviewService.SafeText(bytes, 100);
        // Ordinal checks: culture-aware string search ignores control characters.
        Assert.False(txt.Contains('\u0007'), "control character must be removed");
        Assert.True(txt.Contains('\n'), "newline must be kept");
        Assert.Equal(PreviewKind.Image, Core.Services.PreviewService.KindFor("JPG"));
        // A truncated image is shown as hex, never handed to a decoder partially.
        Assert.Equal(PreviewKind.Hex, Core.Services.PreviewService.Build("png", new byte[10], 1000).Kind);
    }
}
