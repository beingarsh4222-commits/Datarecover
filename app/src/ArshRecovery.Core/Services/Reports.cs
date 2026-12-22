using System.Globalization;
using System.Text;

namespace ArshRecovery.Core.Services;

/// <summary>
/// A report as data: a title, summary lines, a table and notes. The same report
/// is written as CSV (every column, for spreadsheets) or PDF (a readable subset).
/// </summary>
public sealed class ReportTable
{
    public required string Title { get; init; }
    public List<(string Label, string Value)> Summary { get; } = new();
    public required string[] CsvColumns { get; init; }
    public List<string[]> CsvRows { get; } = new();
    /// <summary>PDF columns: header and relative width (characters of the monospaced table font).</summary>
    public required (string Header, int Chars)[] PdfColumns { get; init; }
    public List<string[]> PdfRows { get; } = new();
    public List<string> Notes { get; } = new();
}

public static class ReportWriter
{
    // ------------------------------------------------------------------ CSV

    /// <summary>
    /// RFC 4180 CSV with a UTF-8 BOM (so Excel shows non-English names correctly).
    /// Cells that a spreadsheet would treat as a formula (=, +, -, @, tab, CR) are
    /// prefixed with an apostrophe: file names from a damaged disk are untrusted.
    /// </summary>
    public static string ToCsv(ReportTable t)
    {
        var sb = new StringBuilder();
        sb.Append(string.Join(",", t.CsvColumns.Select(Cell))).Append("\r\n");
        foreach (var r in t.CsvRows) sb.Append(string.Join(",", r.Select(Cell))).Append("\r\n");
        return sb.ToString();
    }

    public static string Cell(string? v)
    {
        v ??= "";
        if (v.Length > 0 && "=+-@\t\r".Contains(v[0]) && !IsPlainNumber(v)) v = "'" + v;
        return v.IndexOfAny([',', '"', '\r', '\n']) >= 0 ? "\"" + v.Replace("\"", "\"\"") + "\"" : v;
    }

    private static bool IsPlainNumber(string v) => double.TryParse(v, NumberStyles.Float, CultureInfo.InvariantCulture, out _);

    public static void WriteCsv(ReportTable t, string path) =>
        File.WriteAllText(path, ToCsv(t), new UTF8Encoding(encoderShouldEmitUTF8Identifier: true));

    // ------------------------------------------------------------------ PDF

    private const double PageW = 842, PageH = 595, Margin = 36; // A4 landscape, points
    private const double TableFont = 7.5, CourierAdvance = 0.6;  // Courier: every glyph is 0.6 em wide

    /// <summary>
    /// Writes a self-contained PDF 1.4 (standard fonts only, no external
    /// resources, no scripts). Text outside Latin-1 is replaced by '?', because
    /// the standard fonts cannot show it; the CSV export keeps the full names.
    /// </summary>
    public static byte[] ToPdf(ReportTable t)
    {
        var pages = Layout(t);
        var pdf = new PdfBuilder();
        int catalog = pdf.Reserve(), pagesObj = pdf.Reserve();
        int fHelv = pdf.Add("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>");
        int fBold = pdf.Add("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica-Bold /Encoding /WinAnsiEncoding >>");
        int fMono = pdf.Add("<< /Type /Font /Subtype /Type1 /BaseFont /Courier /Encoding /WinAnsiEncoding >>");
        var kids = new List<int>();
        for (int i = 0; i < pages.Count; ++i)
        {
            string content = pages[i] + Footer(i + 1, pages.Count);
            byte[] body = Encoding.Latin1.GetBytes(content);
            int c = pdf.AddStream(body);
            int pg = pdf.Add($"<< /Type /Page /Parent {pagesObj} 0 R /MediaBox [0 0 {PageW} {PageH}] " +
                             $"/Resources << /Font << /F1 {fHelv} 0 R /F2 {fBold} 0 R /F3 {fMono} 0 R >> >> /Contents {c} 0 R >>");
            kids.Add(pg);
        }
        pdf.Set(pagesObj, $"<< /Type /Pages /Kids [{string.Join(" ", kids.Select(k => k + " 0 R"))}] /Count {kids.Count} >>");
        pdf.Set(catalog, "<< /Type /Catalog /Pages " + pagesObj + " 0 R >>");
        int info = pdf.Add($"<< /Title ({Escape(t.Title)}) /Producer (ARSH SSD Recovery Pro) /CreationDate (D:{DateTime.UtcNow:yyyyMMddHHmmss}Z) >>");
        return pdf.Finish(catalog, info);
    }

    public static void WritePdf(ReportTable t, string path) => File.WriteAllBytes(path, ToPdf(t));

    /// <summary>Writes CSV or PDF depending on the chosen file's extension.</summary>
    public static void Write(ReportTable t, string path)
    {
        if (Path.GetExtension(path).Equals(".pdf", StringComparison.OrdinalIgnoreCase)) WritePdf(t, path);
        else WriteCsv(t, path);
    }

    private static string Footer(int page, int count) =>
        $"BT /F1 7 Tf {Margin:0} 20 Td (ARSH SSD Recovery Pro - generated {Escape(DateTime.Now.ToString("yyyy-MM-dd HH:mm", CultureInfo.InvariantCulture))} - page {page} of {count}) Tj ET\n";

    private static List<string> Layout(ReportTable t)
    {
        var pages = new List<string>();
        var sb = new StringBuilder();
        double y = PageH - Margin;
        void NewPage() { pages.Add(sb.ToString()); sb.Clear(); y = PageH - Margin; }
        void Line(string font, double size, string text, double x = Margin, double lead = 0)
        {
            if (y - size < 40) NewPage();
            y -= size + lead;
            sb.Append(CultureInfo.InvariantCulture, $"BT /{font} {size:0.##} Tf {x:0.##} {y:0.##} Td ({Escape(text)}) Tj ET\n");
        }

        Line("F2", 15, t.Title);
        y -= 4;
        foreach (var (label, value) in t.Summary)
            foreach (var part in Wrap(label + ": " + value, 150)) Line("F1", 9, part, lead: 2);
        y -= 8;

        // Table: columns scaled to the usable width.
        int totalChars = t.PdfColumns.Sum(c => c.Chars);
        double maxChars = (PageW - 2 * Margin) / (TableFont * CourierAdvance);
        double scale = Math.Min(1.0, maxChars / Math.Max(1, totalChars + t.PdfColumns.Length));
        int[] widths = t.PdfColumns.Select(c => Math.Max(3, (int)(c.Chars * scale))).ToArray();
        string Row(string[] cells)
        {
            var r = new StringBuilder();
            for (int i = 0; i < widths.Length; ++i)
            {
                string v = i < cells.Length ? cells[i] ?? "" : "";
                v = v.Replace('\r', ' ').Replace('\n', ' ');
                if (v.Length > widths[i]) v = v[..Math.Max(0, widths[i] - 1)] + "~";
                r.Append(v.PadRight(widths[i])).Append(' ');
            }
            return r.ToString().TrimEnd();
        }
        string header = Row(t.PdfColumns.Select(c => c.Header).ToArray());
        string rule = new string('-', Math.Min(header.Length + 4, (int)maxChars));
        void Header() { Line("F3", TableFont, header, lead: 1.5); Line("F3", TableFont, rule, lead: 0.5); }
        Header();
        foreach (var r in t.PdfRows)
        {
            if (y - TableFont < 48) { NewPage(); Header(); }
            Line("F3", TableFont, Row(r), lead: 1.5);
        }
        if (t.PdfRows.Count == 0) Line("F1", 9, "(no entries)", lead: 2);
        if (t.Notes.Count > 0)
        {
            y -= 8;
            foreach (var n in t.Notes)
                foreach (var part in Wrap(n, 160)) Line("F1", 8, part, lead: 2);
        }
        pages.Add(sb.ToString());
        return pages;
    }

    private static IEnumerable<string> Wrap(string text, int width)
    {
        var words = text.Split(' ');
        var line = new StringBuilder();
        foreach (var w in words)
        {
            if (line.Length + w.Length + 1 > width && line.Length > 0) { yield return line.ToString(); line.Clear(); }
            if (line.Length > 0) line.Append(' ');
            line.Append(w);
        }
        if (line.Length > 0) yield return line.ToString();
    }

    /// <summary>PDF string literal escaping; non-Latin-1 characters become '?'.</summary>
    public static string Escape(string s)
    {
        var sb = new StringBuilder(s.Length);
        foreach (char c in s)
        {
            if (c is '(' or ')' or '\\') sb.Append('\\').Append(c);
            else if (c < 0x20) sb.Append(' ');
            else if (c > 0xFF || (c >= 0x7F && c < 0xA0)) sb.Append('?');
            else sb.Append(c);
        }
        return sb.ToString();
    }

    private sealed class PdfBuilder
    {
        private readonly List<byte[]?> _objs = new();
        public int Reserve() { _objs.Add(null); return _objs.Count; }
        public int Add(string dict) { _objs.Add(Encoding.Latin1.GetBytes(dict)); return _objs.Count; }
        public void Set(int id, string dict) => _objs[id - 1] = Encoding.Latin1.GetBytes(dict);
        public int AddStream(byte[] data)
        {
            var head = Encoding.Latin1.GetBytes($"<< /Length {data.Length} >>\nstream\n");
            var tail = Encoding.Latin1.GetBytes("\nendstream");
            _objs.Add([.. head, .. data, .. tail]);
            return _objs.Count;
        }
        public byte[] Finish(int root, int info)
        {
            using var ms = new MemoryStream();
            void W(string s) { var b = Encoding.Latin1.GetBytes(s); ms.Write(b, 0, b.Length); }
            W("%PDF-1.4\n%\u00e2\u00e3\u00cf\u00d3\n");
            var offsets = new long[_objs.Count];
            for (int i = 0; i < _objs.Count; ++i)
            {
                offsets[i] = ms.Position;
                W($"{i + 1} 0 obj\n");
                var b = _objs[i] ?? throw new InvalidOperationException("unset PDF object");
                ms.Write(b, 0, b.Length);
                W("\nendobj\n");
            }
            long xref = ms.Position;
            W($"xref\n0 {_objs.Count + 1}\n0000000000 65535 f \n");
            foreach (var o in offsets) W($"{o:D10} 00000 n \n");
            W($"trailer\n<< /Size {_objs.Count + 1} /Root {root} 0 R /Info {info} 0 R >>\nstartxref\n{xref}\n%%EOF\n");
            return ms.ToArray();
        }
    }
}
