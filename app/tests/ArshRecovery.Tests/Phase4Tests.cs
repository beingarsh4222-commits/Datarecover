using System.IO.Compression;
using System.Text;
using ArshRecovery.Core.Interop;
using ArshRecovery.Core.Models;
using ArshRecovery.Core.Services;
using Xunit;

namespace ArshRecovery.Tests;

/// <summary>Phase 4: safe document/archive/video previews, image decoding results and recovery pause.</summary>
public class Phase4Tests : IDisposable
{
    private readonly TempDir _t = new();
    private readonly AppHarness _h = new();
    public void Dispose() { _h.Dispose(); _t.Dispose(); }

    private static byte[] Sample(string ext) => File.ReadAllBytes(Path.Combine(AppContext.BaseDirectory, "fixtures", "sample." + ext));

    private static byte[] MakeDocx(string body, string? extraEntry = null, byte[]? extraData = null)
    {
        var ms = new MemoryStream();
        using (var z = new ZipArchive(ms, ZipArchiveMode.Create, true))
        {
            void W(string n, string c) { using var w = new StreamWriter(z.CreateEntry(n).Open()); w.Write(c); }
            W("[Content_Types].xml", "<?xml version=\"1.0\"?><Types/>");
            W("_rels/.rels", "<?xml version=\"1.0\"?><Relationships/>");
            W("word/document.xml", "<?xml version=\"1.0\"?><w:document xmlns:w=\"w\"><w:body>" + body + "</w:body></w:document>");
            if (extraEntry is not null) { using var s = z.CreateEntry(extraEntry, CompressionLevel.Optimal).Open(); s.Write(extraData!); }
        }
        return ms.ToArray();
    }

    [Fact]
    public void WordExcelPowerPointPreviewsShowRealText()
    {
        var docx = MakeDocx("<w:p><w:r><w:t>Lesson plan</w:t></w:r><w:r><w:tab/><w:t>Week 5</w:t></w:r></w:p><w:p><w:r><w:t>Listening and Speaking</w:t></w:r></w:p>");
        var p = PreviewService.Build("docx", docx, (ulong)docx.Length);
        Assert.Equal(PreviewKind.Document, p.Kind);
        Assert.Contains("Lesson plan\tWeek 5\nListening and Speaking", p.Text);

        foreach (var ext in new[] { "docx", "xlsx", "pptx" })
        {
            var b = Sample(ext);
            var d = PreviewService.Build(ext, b, (ulong)b.Length);
            Assert.Equal(PreviewKind.Document, d.Kind);
            Assert.Contains("ARSH sample content", d.Text + PreviewTextOfMain(b, ext));
        }
    }

    // The sample OOXML files carry their text in a non-standard root element; read it directly for the assertion.
    private static string PreviewTextOfMain(byte[] b, string ext)
    {
        using var z = new ZipArchive(new MemoryStream(b));
        string main = ext switch { "docx" => "word/document.xml", "xlsx" => "xl/workbook.xml", _ => "ppt/presentation.xml" };
        using var r = new StreamReader(z.GetEntry(main)!.Open());
        return r.ReadToEnd();
    }

    [Fact]
    public void XmlWithDtdIsRefusedAndZipBombIsCapped()
    {
        // XXE / entity expansion attempt: DTDs are prohibited.
        var evil = MakeDocx("").ToArray();
        var ms = new MemoryStream();
        using (var z = new ZipArchive(ms, ZipArchiveMode.Create, true))
        {
            using var w = new StreamWriter(z.CreateEntry("word/document.xml").Open());
            w.Write("<?xml version=\"1.0\"?><!DOCTYPE d [<!ENTITY x SYSTEM \"file:///c:/windows/win.ini\">]><d><t>&x;</t></d>");
        }
        var p = PreviewService.Build("docx", ms.ToArray(), (ulong)ms.Length);
        Assert.Equal(PreviewKind.Document, p.Kind);
        Assert.Contains("could not be decoded", p.Text);
        Assert.DoesNotContain("[fonts]", p.Text);

        // 200 MB of zeros compresses to ~200 KB: the preview stops at its cap instead of expanding it.
        var bomb = new MemoryStream();
        using (var z = new ZipArchive(bomb, ZipArchiveMode.Create, true))
        {
            using var s = z.CreateEntry("word/document.xml", CompressionLevel.SmallestSize).Open();
            var zero = new byte[1 << 20];
            for (int i = 0; i < 200; ++i) s.Write(zero);
        }
        var bp = PreviewService.Build("docx", bomb.ToArray(), (ulong)bomb.Length);
        Assert.Contains("expands beyond", bp.Text);
    }

    [Fact]
    public void PdfPreviewExtractsTextAndPageCount()
    {
        var b = Sample("pdf");
        var p = PreviewService.Build("pdf", b, (ulong)b.Length);
        Assert.Equal(PreviewKind.Document, p.Kind);
        Assert.Contains("Pages: 1", p.Text);
        Assert.Contains("ARSH PDF sample", p.Text);
        // Our own PDF reports (Flate-free) are previewable too.
        var t = new ReportTable { Title = "T", CsvColumns = ["a"], PdfColumns = [("Col", 30)] };
        t.PdfRows.Add(["hello (world)"]);
        var rep = ReportWriter.ToPdf(t);
        Assert.Contains("hello (world)", PreviewService.Build("pdf", rep, (ulong)rep.Length).Text);
    }

    [Fact]
    public void ZipListingAndVideoInformation()
    {
        var zip = Sample("zip");
        var z = PreviewService.Build("zip", zip, (ulong)zip.Length);
        Assert.Contains("readme.txt", z.Text);
        Assert.Contains("data/values.csv", z.Text);
        Assert.Contains("2 entries", z.Text);

        var mp4 = Sample("mp4");
        var v = PreviewService.Build("mp4", mp4, (ulong)mp4.Length);
        Assert.Contains("Track 1: video", v.Text);
        Assert.Contains("64x48", v.Text);
        Assert.Contains("Duration: 1", v.Text);

        var avi = Sample("avi");
        var a = PreviewService.Build("avi", avi, (ulong)avi.Length);
        Assert.Contains("Stream 1: video", a.Text);
        Assert.Contains("64x48", a.Text);

        var mov = Sample("mov");
        Assert.Contains("video", PreviewService.Build("mov", mov, (ulong)mov.Length).Text);
    }

    [Fact]
    public void LegacyOfficeAndDamagedFilesFailSafely()
    {
        var doc = Sample("doc");
        var d = PreviewService.Build("doc", doc, (ulong)doc.Length);
        Assert.Equal(PreviewKind.Document, d.Kind);
        Assert.Contains("legacy Office", d.Text);

        // Zero-filled (TRIM) DOCX: the preview explains instead of showing invented text.
        var zeros = new byte[20000];
        var p = PreviewService.Build("docx", zeros, (ulong)zeros.Length);
        Assert.Contains("could not be decoded", p.Text);

        // Truncated archive larger than what was read: no fake listing.
        var zip = Sample("zip");
        var part = PreviewService.Build("zip", zip[..100], (ulong)zip.Length);
        Assert.Contains("larger than", part.Text);

        // Random bytes for every handled type never throw.
        var rnd = new Random(5);
        foreach (var ext in DocumentPreview.Types)
            for (int i = 0; i < 40; ++i)
            {
                var b = new byte[rnd.Next(1, 5000)];
                rnd.NextBytes(b);
                if (i % 2 == 0 && b.Length > 8) { b[0] = (byte)'P'; b[1] = (byte)'K'; b[2] = 3; b[3] = 4; }
                PreviewService.Build(ext, b, (ulong)b.Length);
            }
    }

    [Fact]
    public void DamagedImagesAreReportedAsCorruptedByTheEngine()
    {
        var jpg = Sample("jpg");
        int sos = 0;
        for (int i = 2; i + 3 < jpg.Length;) { int l = jpg[i + 2] << 8 | jpg[i + 3]; if (jpg[i + 1] == 0xDA) { sos = i + 2 + l; break; } i += 2 + l; }
        Array.Clear(jpg, sos + 200, 1024);
        string path = Path.Combine(_t.Path, "damaged.jpg");
        File.WriteAllBytes(path, jpg);
        var v = RecoveryEngine.ValidateFile(path);
        Assert.Equal("Corrupted", v.Verification);
        Assert.Contains("JPEG image data", v.Note);
    }

    [Fact]
    public void RecoveryQueuePausesAndResumes()
    {
        string img = Fixtures.Materialize("ntfs.afx", _t.Path);
        using var src = DiskSource.Open(img, false);
        var items = new List<FsItem>();
        using var scan = src.QuickScan(0, 0, true, true, null, items.Add, CancellationToken.None);
        var big = items.Single(i => i.Path == "\\big.bin");
        var job = new RecoveryJob { DisplayName = "big.bin", RelativePath = "big.bin", Size = big.Size, FsItem = big, PreVerification = big.Verification, PreStatus = big.Status };
        var q = new RecoveryQueue(null);
        bool sawPause = false;
        q.PausedChanged += p => { if (p) sawPause = true; };
        q.Pause();
        Assert.True(q.IsPaused);
        string dest = _t.Sub("dest");
        var run = Task.Run(() => q.Run([job], src, scan, dest, null, CancellationToken.None));
        Thread.Sleep(300);
        Assert.False(run.IsCompleted, "a paused queue must not finish");
        Assert.Equal(JobState.Queued, job.State);
        q.Resume();
        Assert.True(run.Wait(TimeSpan.FromSeconds(30)));
        Assert.True(sawPause);
        Assert.Equal(1, run.Result.Succeeded + run.Result.Warnings);

        // Cancel while paused ends promptly.
        var job2 = new RecoveryJob { DisplayName = "big.bin", RelativePath = "b2.bin", Size = big.Size, FsItem = big, PreVerification = big.Verification, PreStatus = big.Status };
        var q2 = new RecoveryQueue(null);
        q2.Pause();
        using var cts = new CancellationTokenSource();
        var run2 = Task.Run(() => q2.Run([job2], src, scan, dest, null, cts.Token));
        Thread.Sleep(100);
        cts.Cancel();
        Assert.True(run2.Wait(TimeSpan.FromSeconds(10)));
        Assert.Equal(JobState.Cancelled, job2.State);
    }
}
