using System.Globalization;

namespace ArshRecovery.Core;

public static class Formatting
{
    private static readonly string[] Units = ["B", "KB", "MB", "GB", "TB", "PB"];

    public static string Bytes(ulong b)
    {
        double v = b;
        int u = 0;
        while (v >= 1024 && u < Units.Length - 1) { v /= 1024; ++u; }
        return u == 0 ? $"{b} B" : v.ToString(v >= 100 ? "0" : v >= 10 ? "0.0" : "0.00", CultureInfo.InvariantCulture) + " " + Units[u];
    }

    public static string Bytes(long b) => b < 0 ? "-" : Bytes((ulong)b);

    public static string Duration(TimeSpan t)
    {
        if (t.TotalSeconds < 1) return "<1 s";
        if (t.TotalHours >= 1) return $"{(int)t.TotalHours} h {t.Minutes} min";
        if (t.TotalMinutes >= 1) return $"{t.Minutes} min {t.Seconds} s";
        return $"{t.Seconds} s";
    }

    public static string UnixTime(long seconds) =>
        seconds <= 0 ? "" : DateTimeOffset.FromUnixTimeSeconds(seconds).LocalDateTime.ToString("yyyy-MM-dd HH:mm", CultureInfo.InvariantCulture);

    /// <summary>Human-readable explanation of a verification verdict.</summary>
    public static string VerificationText(string v) => v switch
    {
        "StructureValid" => "Verified: file structure is complete",
        "HeaderValid" => "Header verified; full check during recovery",
        "NoValidator" => "Readable; this type cannot be structurally verified",
        "Zeroed" => "Data is zeros: likely erased by SSD TRIM (not recoverable)",
        "Mismatch" => "Contents do not match the file type: likely overwritten",
        "Unreadable" => "Read errors in the data",
        "Unsupported" => "Compressed or encrypted: not recoverable by raw read",
        "Truncated" => "Incomplete or fragmented: may be partially recoverable",
        "Corrupted" => "Content checks failed (CRC errors / broken objects): damaged or overwritten",
        "NotChecked" => "Not verified yet",
        _ => v,
    };

    /// <summary>True only for verdicts where recovery is worth offering.</summary>
    public static bool IsRecoverable(string v) => v is "StructureValid" or "HeaderValid" or "NoValidator" or "Truncated" or "NotChecked";

    public const string SsdWarning =
        "Important: on SSDs, deleted data is often erased permanently by TRIM and background garbage collection, " +
        "sometimes within seconds of deletion. Encrypted volumes (BitLocker) cannot be recovered without unlocking, " +
        "and overwritten sectors cannot be recovered by any software. Stop using the drive immediately to maximise " +
        "the chance of recovery, and never recover files onto the same disk.";
}
