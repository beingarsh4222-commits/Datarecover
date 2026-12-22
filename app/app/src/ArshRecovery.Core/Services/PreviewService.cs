using System.Text;

namespace ArshRecovery.Core.Services;

public enum PreviewKind { None, Image, Text, Hex, Document }

/// <summary>
/// Preview data for a candidate file. Recovered data is untrusted: previews
/// are built from bytes in memory only; nothing is ever executed or handed to
/// a shell handler.
/// </summary>
public sealed class PreviewData
{
    public PreviewKind Kind { get; init; }
    public byte[] Bytes { get; init; } = [];
    public string Text { get; init; } = "";
    public bool Truncated { get; init; }
    /// <summary>For Document previews: what the text shows (e.g. "Word document text").</summary>
    public string Title { get; init; } = "";
}

public static class PreviewService
{
    private static readonly HashSet<string> ImageTypes = ["jpg", "jpeg", "png", "gif", "bmp", "tif", "tiff"];
    private static readonly HashSet<string> TextTypes = ["txt", "csv", "log", "xml", "json", "ini", "md", "html", "htm"];

    /// <summary>How many bytes the preview needs: documents and archives need the whole file (up to 32 MB).</summary>
    public static int BytesWanted(string type, ulong size, int previewMaxKb)
    {
        long max = Math.Max(64, previewMaxKb) * 1024L;
        if (DocumentPreview.Handles(type)) max = Math.Max(max, DocumentPreview.MaxDocumentBytes);
        return (int)Math.Min((ulong)max, size);
    }

    public static PreviewKind KindFor(string type)
    {
        type = type.ToLowerInvariant();
        if (DocumentPreview.Handles(type)) return PreviewKind.Document;
        if (ImageTypes.Contains(type)) return PreviewKind.Image;
        if (TextTypes.Contains(type)) return PreviewKind.Text;
        return PreviewKind.Hex;
    }

    public static PreviewData Build(string type, byte[] bytes, ulong fullSize)
    {
        bool truncated = (ulong)bytes.Length < fullSize;
        var kind = KindFor(type);
        if (kind == PreviewKind.Image && !truncated) return new PreviewData { Kind = PreviewKind.Image, Bytes = bytes };
        if (DocumentPreview.Handles(type) && DocumentPreview.Build(type, bytes, fullSize) is { } doc)
            return new PreviewData { Kind = PreviewKind.Document, Bytes = bytes, Text = doc.Text, Title = doc.Title, Truncated = truncated };
        if (kind == PreviewKind.Text)
            return new PreviewData { Kind = PreviewKind.Text, Bytes = bytes, Text = SafeText(bytes, 200_000), Truncated = truncated };
        return new PreviewData { Kind = PreviewKind.Hex, Bytes = bytes, Text = HexDump(bytes, 64 * 1024), Truncated = truncated };
    }

    public static string SafeText(byte[] b, int maxChars)
    {
        string s = Encoding.UTF8.GetString(b);
        var sb = new StringBuilder(Math.Min(s.Length, maxChars));
        foreach (char c in s)
        {
            if (sb.Length >= maxChars) break;
            sb.Append(c is '\n' or '\r' or '\t' || !char.IsControl(c) ? c : '·');
        }
        return sb.ToString();
    }

    public static string HexDump(byte[] b, int max)
    {
        int n = Math.Min(b.Length, max);
        var sb = new StringBuilder(n * 4 + 64);
        for (int i = 0; i < n; i += 16)
        {
            sb.Append(i.ToString("X8")).Append("  ");
            for (int k = 0; k < 16; ++k) sb.Append(i + k < n ? b[i + k].ToString("X2") + " " : "   ");
            sb.Append(' ');
            for (int k = 0; k < 16 && i + k < n; ++k) { byte c = b[i + k]; sb.Append(c >= 32 && c < 127 ? (char)c : '.'); }
            sb.Append('\n');
        }
        return sb.ToString();
    }
}
