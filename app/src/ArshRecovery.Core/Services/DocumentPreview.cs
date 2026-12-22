using System.Globalization;
using System.IO.Compression;
using System.Text;
using System.Xml;

namespace ArshRecovery.Core.Services;

/// <summary>
/// Safe, in-memory previews of documents, archives and media. Recovered data is
/// untrusted: nothing is written to disk, opened by another program or executed.
/// XML is read with DTDs prohibited and no resolver; every decompression is
/// size-capped (zip bombs), and every parser is bounds-checked.
/// </summary>
public static class DocumentPreview
{
    public const int MaxDocumentBytes = 32 << 20;   // what the Preview screen reads for these types
    private const long MaxEntryBytes = 16L << 20;    // per decompressed ZIP entry
    private const int MaxChars = 200_000;

    public static readonly HashSet<string> Types = ["docx", "xlsx", "pptx", "pdf", "zip", "doc", "xls", "ppt", "ole", "mp4", "mov", "avi", "mkv"];

    public static bool Handles(string type) => Types.Contains(type.ToLowerInvariant());

    /// <summary>Returns (title, text) or null when no preview can be produced.</summary>
    public static (string Title, string Text)? Build(string type, byte[] b, ulong fullSize)
    {
        bool whole = (ulong)b.Length >= fullSize;
        try
        {
            switch (type.ToLowerInvariant())
            {
                case "docx": return whole ? Docx(b) : TooLarge(fullSize);
                case "xlsx": return whole ? Xlsx(b) : TooLarge(fullSize);
                case "pptx": return whole ? Pptx(b) : TooLarge(fullSize);
                case "zip": return whole ? ZipList(b) : TooLarge(fullSize);
                case "pdf": return Pdf(b, whole);
                case "doc": case "xls": case "ppt": case "ole": return OleStrings(b, whole);
                case "mp4": case "mov": return Bmff(b, fullSize);
                case "avi": return Avi(b);
                case "mkv": return Mkv(b);
            }
        }
        catch (Exception ex) when (ex is InvalidDataException or XmlException or IOException or ArgumentException
                                       or IndexOutOfRangeException or OverflowException or NotSupportedException)
        {
            return ("Preview not possible", "The file's contents could not be decoded: " + ex.Message +
                    "\n\nThis usually means the data is damaged (overwritten, zero-filled or incomplete). The hex view shows the raw bytes.");
        }
        return null;
    }

    private static (string, string) TooLarge(ulong size) =>
        ("Preview not possible", $"This file ({Formatting.Bytes(size)}) is larger than the {MaxDocumentBytes >> 20} MB preview limit; its contents are listed only after recovery.");

    // ------------------------------------------------------------------ ZIP helpers

    private static ZipArchive Open(byte[] b) => new(new MemoryStream(b, writable: false), ZipArchiveMode.Read);

    private static byte[]? ReadEntry(ZipArchive z, string name)
    {
        var e = z.GetEntry(name);
        if (e is null) return null;
        using var s = e.Open();
        using var ms = new MemoryStream();
        var buf = new byte[81920];
        int n;
        while ((n = s.Read(buf, 0, buf.Length)) > 0)
        {
            if (ms.Length + n > MaxEntryBytes) throw new InvalidDataException($"'{name}' expands beyond {MaxEntryBytes >> 20} MB");
            ms.Write(buf, 0, n);
        }
        return ms.ToArray();
    }

    private static XmlReader Xml(byte[] data) => XmlReader.Create(new MemoryStream(data), new XmlReaderSettings
    {
        DtdProcessing = DtdProcessing.Prohibit, XmlResolver = null, IgnoreComments = true, IgnoreProcessingInstructions = true,
        MaxCharactersInDocument = 64L << 20,
    });

    // ------------------------------------------------------------------ Word

    private static (string, string) Docx(byte[] b)
    {
        using var z = Open(b);
        var xml = ReadEntry(z, "word/document.xml") ?? throw new InvalidDataException("word/document.xml is missing");
        var sb = new StringBuilder();
        using var r = Xml(xml);
        while (r.Read() && sb.Length < MaxChars)
        {
            if (r.NodeType == XmlNodeType.Element)
            {
                switch (r.LocalName)
                {
                    case "t": if (!r.IsEmptyElement) sb.Append(r.ReadElementContentAsString()); break;
                    case "tab": sb.Append('\t'); break;
                    case "br": case "cr": sb.Append('\n'); break;
                }
            }
            else if (r.NodeType == XmlNodeType.EndElement && r.LocalName == "p") sb.Append('\n');
        }
        return ("Word document text", Clip(sb));
    }

    // ------------------------------------------------------------------ Excel

    private static (string, string) Xlsx(byte[] b)
    {
        using var z = Open(b);
        var shared = new List<string>();
        if (ReadEntry(z, "xl/sharedStrings.xml") is { } ss)
        {
            using var r = Xml(ss);
            StringBuilder? cur = null;
            while (r.Read())
            {
                if (r.NodeType == XmlNodeType.Element && r.LocalName == "si") cur = new StringBuilder();
                else if (r.NodeType == XmlNodeType.Element && r.LocalName == "t" && cur is not null && !r.IsEmptyElement) cur.Append(r.ReadElementContentAsString());
                if (r.NodeType == XmlNodeType.EndElement && r.LocalName == "si" && cur is not null) { shared.Add(cur.ToString()); cur = null; }
            }
        }
        var names = new List<string>();
        if (ReadEntry(z, "xl/workbook.xml") is { } wb)
        {
            using var r = Xml(wb);
            while (r.Read()) if (r.NodeType == XmlNodeType.Element && r.LocalName == "sheet") names.Add(r.GetAttribute("name") ?? "");
        }
        var sheets = z.Entries.Where(e => e.FullName.StartsWith("xl/worksheets/sheet", StringComparison.Ordinal) && e.FullName.EndsWith(".xml"))
                              .OrderBy(e => SheetNo(e.FullName)).Take(5).ToList();
        if (sheets.Count == 0 && names.Count == 0) throw new InvalidDataException("no worksheets found");
        var sb = new StringBuilder();
        for (int i = 0; i < sheets.Count && sb.Length < MaxChars; ++i)
        {
            sb.Append("=== ").Append(i < names.Count ? names[i] : sheets[i].Name).Append(" ===\n");
            var data = ReadEntry(z, sheets[i].FullName)!;
            using var r = Xml(data);
            int rows = 0;
            var line = new List<string>();
            string? t = null, cref = null;
            while (r.Read() && rows < 200)
            {
                if (r.NodeType == XmlNodeType.Element && r.LocalName == "c") { t = r.GetAttribute("t"); cref = r.GetAttribute("r"); }
                else if (r.NodeType == XmlNodeType.Element && (r.LocalName == "v" || (r.LocalName == "t" && t == "inlineStr")) && !r.IsEmptyElement)
                {
                    string v = r.ReadElementContentAsString();
                    if (t == "s" && int.TryParse(v, NumberStyles.Integer, CultureInfo.InvariantCulture, out int k)) v = k >= 0 && k < shared.Count ? shared[k] : "";
                    else if (t == "b") v = v == "1" ? "TRUE" : "FALSE";
                    int col = ColumnIndex(cref);
                    while (line.Count < col) line.Add("");
                    line.Add(v);
                }
                else if (r.NodeType == XmlNodeType.EndElement && r.LocalName == "row") { sb.Append(string.Join("\t", line)).Append('\n'); line.Clear(); ++rows; }
            }
            if (rows == 200) sb.Append("... (first 200 rows shown)\n");
            sb.Append('\n');
        }
        return ("Excel workbook contents", Clip(sb));
    }

    private static int SheetNo(string n) => int.TryParse(new string(n.Where(char.IsDigit).ToArray()), out int v) ? v : 0;

    private static int ColumnIndex(string? cellRef)
    {
        if (string.IsNullOrEmpty(cellRef)) return 0;
        int c = 0;
        foreach (char ch in cellRef) { if (ch is >= 'A' and <= 'Z') c = c * 26 + (ch - 'A' + 1); else break; }
        return Math.Max(0, Math.Min(c - 1, 255));
    }

    // ------------------------------------------------------------------ PowerPoint

    private static (string, string) Pptx(byte[] b)
    {
        using var z = Open(b);
        var slides = z.Entries.Where(e => e.FullName.StartsWith("ppt/slides/slide", StringComparison.Ordinal) && e.FullName.EndsWith(".xml"))
                              .OrderBy(e => SheetNo(e.FullName)).ToList();
        if (slides.Count == 0 && z.GetEntry("ppt/presentation.xml") is null) throw new InvalidDataException("no slides found");
        var sb = new StringBuilder();
        foreach (var s in slides)
        {
            if (sb.Length > MaxChars) break;
            sb.Append("=== Slide ").Append(SheetNo(s.FullName)).Append(" ===\n");
            using var r = Xml(ReadEntry(z, s.FullName)!);
            while (r.Read())
            {
                if (r.NodeType == XmlNodeType.Element && r.LocalName == "t" && !r.IsEmptyElement) sb.Append(r.ReadElementContentAsString());
                else if (r.NodeType == XmlNodeType.EndElement && r.LocalName == "p") sb.Append('\n');
            }
            sb.Append('\n');
        }
        if (slides.Count == 0) sb.Append("(presentation has no slides)");
        return ($"PowerPoint text ({slides.Count} slide(s))", Clip(sb));
    }

    // ------------------------------------------------------------------ ZIP

    private static (string, string) ZipList(byte[] b)
    {
        using var z = Open(b);
        var sb = new StringBuilder();
        sb.Append($"{"Size",14}  {"Packed",14}  {"Modified",16}  Name\n");
        long total = 0;
        int n = 0;
        foreach (var e in z.Entries)
        {
            if (++n > 2000) { sb.Append("... (first 2000 entries shown)\n"); break; }
            total += e.Length;
            sb.Append($"{e.Length,14:N0}  {e.CompressedLength,14:N0}  {e.LastWriteTime:yyyy-MM-dd HH:mm}  {e.FullName}\n");
        }
        sb.Append($"\n{z.Entries.Count:N0} entries, {Formatting.Bytes((ulong)Math.Max(0, total))} uncompressed. Contents are listed, never extracted or run.");
        return ("ZIP archive contents", sb.ToString());
    }

    // ------------------------------------------------------------------ PDF

    private static (string, string) Pdf(byte[] b, bool whole)
    {
        string latin = Encoding.Latin1.GetString(b);
        int pages = CountToken(latin, "/Type /Page") - CountToken(latin, "/Type /Pages") + CountToken(latin, "/Type/Page") - CountToken(latin, "/Type/Pages");
        var sb = new StringBuilder();
        int idx = 0, streams = 0, decoded = 0;
        while (sb.Length < MaxChars && (idx = latin.IndexOf("stream", idx, StringComparison.Ordinal)) >= 0)
        {
            int dictStart = latin.LastIndexOf("<<", idx, Math.Min(idx, 2048), StringComparison.Ordinal);
            int start = idx + 6;
            if (start < latin.Length && latin[start] == '\r') ++start;
            if (start < latin.Length && latin[start] == '\n') ++start;
            int end = latin.IndexOf("endstream", start, StringComparison.Ordinal);
            if (end < 0 || (idx >= 3 && latin.Substring(idx - 3, 3) == "end")) { idx = start; if (end < 0) break; continue; }
            string dict = dictStart >= 0 ? latin[dictStart..idx] : "";
            idx = end + 9;
            if (dict.Contains("/Subtype /Image") || dict.Contains("/Subtype/Image") || dict.Contains("/XRef") || dict.Contains("/ObjStm")) continue;
            ++streams;
            byte[] raw = b.AsSpan(start, end - start).ToArray();
            byte[]? content = null;
            if (dict.Contains("/FlateDecode")) { if (!dict.Contains("/DecodeParms")) content = Inflate(raw); }
            else if (!dict.Contains("/Filter")) content = raw;
            if (content is null) continue;
            string text = PdfText(Encoding.Latin1.GetString(content));
            if (text.Trim().Length == 0) continue;
            ++decoded;
            sb.Append(text).Append("\n\n");
        }
        string head = $"Pages: {Math.Max(pages, 0)}   Content streams read: {decoded} of {streams}" + (whole ? "" : "   (only the first part of the file was loaded)") + "\n\n";
        if (sb.Length == 0)
            sb.Append("No readable text was found. The pages may be scanned images, use fonts with custom encodings, or the content is damaged.");
        return ("PDF text (layout not reproduced)", head + Clip(sb));
    }

    private static int CountToken(string s, string t) { int c = 0, i = 0; while ((i = s.IndexOf(t, i, StringComparison.Ordinal)) >= 0) { ++c; i += t.Length; } return c; }

    private static byte[]? Inflate(byte[] raw)
    {
        try
        {
            using var z = new ZLibStream(new MemoryStream(raw), CompressionMode.Decompress);
            using var ms = new MemoryStream();
            var buf = new byte[65536];
            int n;
            while ((n = z.Read(buf, 0, buf.Length)) > 0) { if (ms.Length + n > MaxEntryBytes) return null; ms.Write(buf, 0, n); }
            return ms.ToArray();
        }
        catch (InvalidDataException) { return null; }
    }

    /// <summary>Text-showing operators (Tj, TJ, ', ") with line breaks from T*, Td and ET.</summary>
    private static string PdfText(string c)
    {
        var sb = new StringBuilder();
        var pending = new StringBuilder();
        var nums = new List<double>();
        int i = 0;
        while (i < c.Length && sb.Length < MaxChars)
        {
            char ch = c[i];
            if (ch == '(')
            {
                int depth = 1; ++i;
                while (i < c.Length && depth > 0)
                {
                    char x = c[i++];
                    if (x == '\\' && i < c.Length)
                    {
                        char e = c[i++];
                        switch (e)
                        {
                            case 'n': pending.Append('\n'); break;
                            case 'r': break;
                            case 't': pending.Append('\t'); break;
                            case '(': case ')': case '\\': pending.Append(e); break;
                            default:
                                if (e is >= '0' and <= '7')
                                {
                                    int v = e - '0', k = 0;
                                    while (k < 2 && i < c.Length && c[i] is >= '0' and <= '7') { v = v * 8 + (c[i++] - '0'); ++k; }
                                    pending.Append((char)(v & 0xFF));
                                }
                                break;
                        }
                    }
                    else if (x == '(') { ++depth; pending.Append(x); }
                    else if (x == ')') { if (--depth > 0) pending.Append(x); }
                    else pending.Append(x);
                }
                continue;
            }
            if (ch == '<' && i + 1 < c.Length && c[i + 1] != '<')
            {
                int e = c.IndexOf('>', i);
                if (e < 0) break;
                string hex = new string(c[(i + 1)..e].Where(Uri.IsHexDigit).ToArray());
                if (hex.Length % 2 == 1) hex += "0";
                for (int k = 0; k + 1 < hex.Length; k += 2) pending.Append((char)Convert.ToByte(hex.Substring(k, 2), 16));
                i = e + 1;
                continue;
            }
            if (char.IsLetter(ch) || ch is '\'' or '"' or '*')
            {
                int s = i;
                while (i < c.Length && (char.IsLetter(c[i]) || c[i] is '*' or '\'' or '"')) ++i;
                string op = c[s..i];
                switch (op)
                {
                    case "Tj": case "TJ": sb.Append(pending); break;
                    case "'": case "\"": sb.Append('\n').Append(pending); break;
                    case "T*": case "ET": sb.Append('\n'); break;
                    case "Td": case "TD": if (nums.Count >= 2 && Math.Abs(nums[^1]) > 0.01) sb.Append('\n'); else sb.Append(' '); break;
                }
                if (op is "Tj" or "TJ" or "'" or "\"" or "BT" or "ET") pending.Clear();
                nums.Clear();
                continue;
            }
            if (char.IsDigit(ch) || ch is '-' or '.' or '+')
            {
                int s = i;
                while (i < c.Length && (char.IsDigit(c[i]) || c[i] is '-' or '.' or '+')) ++i;
                if (double.TryParse(c[s..i], NumberStyles.Float, CultureInfo.InvariantCulture, out double d))
                {
                    nums.Add(d);
                    // A large negative kerning value inside TJ is a word gap.
                    if (d < -200 && pending.Length > 0) pending.Append(' ');
                }
                continue;
            }
            ++i;
        }
        // Keep printable text only (CID fonts produce glyph numbers, not characters).
        var outp = new StringBuilder(sb.Length);
        foreach (char x in sb.ToString()) outp.Append(x is '\n' or '\t' || (x >= 0x20 && x != 0x7F && !(x >= 0x80 && x < 0xA0)) ? x : ' ');
        return outp.ToString();
    }

    // ------------------------------------------------------------------ legacy Office (OLE)

    private static (string, string) OleStrings(byte[] b, bool whole)
    {
        if (b.Length < 8 || !(b[0] == 0xD0 && b[1] == 0xCF && b[2] == 0x11 && b[3] == 0xE0)) throw new InvalidDataException("not an OLE compound file");
        var lines = new List<string>();
        var seen = new HashSet<string>();
        void Add(string s) { s = s.Trim(); if (s.Length >= 5 && seen.Add(s) && lines.Count < 3000) lines.Add(s); }
        // UTF-16LE runs (Word/Excel/PowerPoint store most text as UTF-16).
        var u = new StringBuilder();
        for (int i = 0; i + 1 < b.Length; i += 2)
        {
            char ch = (char)(b[i] | b[i + 1] << 8);
            if (ch is '\r' or '\n') { Add(u.ToString()); u.Clear(); }
            else if (!char.IsControl(ch) && !char.IsSurrogate(ch) && ch < 0xFFF0 && (ch < 0x3000 || char.IsLetter(ch))) u.Append(ch);
            else { Add(u.ToString()); u.Clear(); }
        }
        Add(u.ToString());
        // 8-bit runs (older files and compressed Word text).
        var a = new StringBuilder();
        foreach (byte x in b)
        {
            if (x is >= 0x20 and < 0x7F || x >= 0xA0) a.Append((char)x);
            else { if (a.Length >= 8) Add(a.ToString()); a.Clear(); }
        }
        if (a.Length >= 8) Add(a.ToString());
        string head = "Text fragments found in the file (legacy Office binary format; formatting and order are not reproduced)" +
                      (whole ? "" : " - first part of the file only") + ":\n\n";
        return ("Legacy Office text fragments", head + Clip(new StringBuilder(string.Join("\n", lines))));
    }

    // ------------------------------------------------------------------ video

    private static (string, string) Bmff(byte[] b, ulong fullSize)
    {
        var sb = new StringBuilder();
        long pos = 0;
        bool moov = false, mdat = false;
        int boxes = 0;
        while (pos + 8 <= b.Length && boxes++ < 10000)
        {
            ulong size = BE32(b, pos);
            string type = Encoding.ASCII.GetString(b, (int)pos + 4, 4);
            long hdr = 8;
            if (size == 1) { if (pos + 16 > b.Length) break; size = BE64(b, pos + 8); hdr = 16; }
            else if (size == 0) size = fullSize - (ulong)pos;
            if (size < (ulong)hdr) throw new InvalidDataException($"invalid box size at offset {pos}");
            if (type == "ftyp" && pos + 12 <= b.Length) sb.Append("Brand: ").Append(Encoding.ASCII.GetString(b, (int)pos + 8, 4)).Append('\n');
            else if (type == "mdat") { mdat = true; sb.Append($"Media data: {Formatting.Bytes(size)} at offset {pos:N0}\n"); }
            else if (type == "moov" && pos + (long)size <= b.Length) { moov = true; Moov(b, pos + hdr, pos + (long)size, sb); }
            else if (type == "moov") sb.Append("Movie header (moov) lies beyond the loaded part of the file.\n");
            if ((ulong)pos + size > (ulong)b.Length) { if (type != "mdat" && type != "moov") sb.Append($"Box '{San(type)}' continues beyond the loaded data.\n"); break; }
            pos += (long)size;
        }
        if (!moov) sb.Append("No complete movie header (moov) in the loaded data: stream information unavailable.\n");
        if (!mdat) sb.Append("No media data box (mdat) found in the loaded data.\n");
        return ("Video container information", sb.ToString());
    }

    private static void Moov(byte[] b, long start, long end, StringBuilder sb)
    {
        int track = 0;
        foreach (var (type, s, e) in Children(b, start, end))
        {
            if (type == "mvhd" && s + 20 <= e)
            {
                int v = b[s];
                ulong ts = v == 1 ? BE32(b, s + 20) : BE32(b, s + 12);
                ulong dur = v == 1 ? BE64(b, s + 24) : BE32(b, s + 16);
                if (ts > 0) sb.Append(CultureInfo.InvariantCulture, $"Duration: {dur / (double)ts:0.###} s\n");
            }
            else if (type == "trak")
            {
                ++track;
                string handler = "?", codec = "?", dims = "";
                foreach (var (t2, s2, e2) in Children(b, s, e))
                {
                    if (t2 == "tkhd" && e2 - s2 >= 84)
                    {
                        ulong w = BE32(b, e2 - 8) >> 16, h = BE32(b, e2 - 4) >> 16;
                        if (w > 0 && h > 0) dims = $" {w}x{h}";
                    }
                    if (t2 != "mdia") continue;
                    foreach (var (t3, s3, e3) in Children(b, s2, e2))
                    {
                        if (t3 == "hdlr" && s3 + 12 <= e3) handler = Encoding.ASCII.GetString(b, (int)s3 + 8, 4);
                        if (t3 != "minf") continue;
                        foreach (var (t4, s4, e4) in Children(b, s3, e3))
                        {
                            if (t4 != "stbl") continue;
                            foreach (var (t5, s5, e5) in Children(b, s4, e4))
                                if (t5 == "stsd" && s5 + 16 <= e5) codec = Encoding.ASCII.GetString(b, (int)s5 + 12, 4);
                        }
                    }
                }
                string kind = handler switch { "vide" => "video", "soun" => "audio", "text" or "sbtl" => "subtitles", _ => San(handler) };
                sb.Append($"Track {track}: {kind}, codec '{San(codec)}'{dims}\n");
            }
        }
        if (track == 0) sb.Append("The movie header lists no tracks (damaged or empty).\n");
    }

    private static IEnumerable<(string Type, long Start, long End)> Children(byte[] b, long start, long end)
    {
        long p = start;
        int guard = 0;
        while (p + 8 <= end && guard++ < 4096)
        {
            ulong size = BE32(b, p);
            long hdr = 8;
            if (size == 1) { if (p + 16 > end) yield break; size = BE64(b, p + 8); hdr = 16; }
            if (size < (ulong)hdr || (ulong)(end - p) < size) yield break;
            yield return (Encoding.ASCII.GetString(b, (int)p + 4, 4), p + hdr, p + (long)size);
            p += (long)size;
        }
    }

    private static (string, string) Avi(byte[] b)
    {
        if (b.Length < 12 || Encoding.ASCII.GetString(b, 0, 4) != "RIFF") throw new InvalidDataException("not a RIFF file");
        var sb = new StringBuilder();
        sb.Append("Form: ").Append(San(Encoding.ASCII.GetString(b, 8, 4))).Append('\n');
        int streams = 0;
        long p = 12;
        void Walk(long s, long e, int depth)
        {
            while (s + 8 <= e && depth < 6)
            {
                string id = Encoding.ASCII.GetString(b, (int)s, 4);
                long len = (long)LE32(b, s + 4);
                long body = s + 8, next = body + len + (len & 1);
                if (next > b.Length) next = b.Length;
                if (id == "LIST" && body + 4 <= next) Walk(body + 4, next, depth + 1);
                else if (id == "avih" && body + 40 <= next)
                {
                    ulong usec = LE32(b, body), frames = LE32(b, body + 16), w = LE32(b, body + 32), h = LE32(b, body + 36);
                    sb.Append(CultureInfo.InvariantCulture, $"Frames: {frames:N0}, {w}x{h}");
                    if (usec > 0) sb.Append(CultureInfo.InvariantCulture, $", {1e6 / usec:0.##} fps, duration {frames * usec / 1e6:0.###} s");
                    sb.Append('\n');
                }
                else if (id == "strh" && body + 8 <= next)
                {
                    ++streams;
                    string kind = Encoding.ASCII.GetString(b, (int)body, 4) switch { "vids" => "video", "auds" => "audio", "txts" => "text", var o => San(o) };
                    sb.Append($"Stream {streams}: {kind}, handler '{San(Encoding.ASCII.GetString(b, (int)body + 4, 4))}'\n");
                }
                else if (id == "movi") { }
                if (next <= s) break;
                s = next;
            }
        }
        Walk(p, b.Length, 0);
        if (streams == 0) sb.Append("No stream headers found in the loaded data.\n");
        return ("Video container information", sb.ToString());
    }

    private static (string, string) Mkv(byte[] b)
    {
        if (b.Length < 4 || !(b[0] == 0x1A && b[1] == 0x45 && b[2] == 0xDF && b[3] == 0xA3)) throw new InvalidDataException("not an EBML file");
        string latin = Encoding.Latin1.GetString(b, 0, Math.Min(b.Length, 4096));
        string doc = latin.Contains("webm") ? "WebM" : latin.Contains("matroska") ? "Matroska" : "unknown";
        return ("Video container information", $"Container: {doc} (EBML)\nStream details for Matroska are not decoded; the structure check result is shown in the details panel.");
    }

    // ------------------------------------------------------------------ helpers

    private static ulong BE32(byte[] b, long p) => p + 4 <= b.Length ? (ulong)(b[p] << 24 | b[p + 1] << 16 | b[p + 2] << 8 | b[p + 3]) & 0xFFFFFFFF : 0;
    private static ulong BE64(byte[] b, long p) => BE32(b, p) << 32 | BE32(b, p + 4);
    private static ulong LE32(byte[] b, long p) => p + 4 <= b.Length ? (ulong)(b[p] | b[p + 1] << 8 | b[p + 2] << 16 | b[p + 3] << 24) & 0xFFFFFFFF : 0;
    private static string San(string s) => new(s.Select(c => c is >= ' ' and < (char)0x7F ? c : '?').ToArray());

    private static string Clip(StringBuilder sb)
    {
        string s = sb.ToString();
        if (s.Length > MaxChars) s = s[..MaxChars] + "\n... (preview shortened)";
        var o = new StringBuilder(s.Length);
        foreach (char c in s) o.Append(c is '\n' or '\t' || !char.IsControl(c) ? c : ' ');
        return o.ToString().Trim();
    }
}
