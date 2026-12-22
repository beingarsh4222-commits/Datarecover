using System.Text.Json;
using System.Text.Json.Serialization;

namespace ArshRecovery.Core.Models;

public sealed class VolumeInfo
{
    public string Mount { get; set; } = "";
    public string Label { get; set; } = "";
    public string Fs { get; set; } = "";
    public ulong Offset { get; set; }
    public ulong Length { get; set; }
}

public sealed class DiskInfo
{
    public long Number { get; set; }
    public string Path { get; set; } = "";
    public string Model { get; set; } = "";
    public string Serial { get; set; } = "";
    public string Bus { get; set; } = "";
    public ulong Size { get; set; }
    public uint LogicalSector { get; set; }
    public uint PhysicalSector { get; set; }
    public bool Removable { get; set; }
    public bool External { get; set; }
    public bool Ssd { get; set; }
    public bool Trim { get; set; }
    public bool System { get; set; }
    public List<VolumeInfo> Volumes { get; set; } = new();

    [JsonIgnore] public string DisplayName => string.IsNullOrWhiteSpace(Model) ? Path : $"{Model}  ({Path})";
    [JsonIgnore] public string MediaKind => Ssd ? "SSD" : "HDD/Other";
}

public sealed class PartitionInfo
{
    public int Index { get; set; }
    public string Scheme { get; set; } = "";
    public ulong Offset { get; set; }
    public ulong Length { get; set; }
    public string Type { get; set; } = "";
    public string GptType { get; set; } = "";
    public string Name { get; set; } = "";
    public uint MbrType { get; set; }
    public string Fs { get; set; } = "";
    [JsonPropertyName("aligned_4k")] public bool Aligned4k { get; set; }
    public bool AlignedPhysical { get; set; }

    [JsonIgnore] public string DisplayName =>
        $"#{Index} {Fs} {Formatting.Bytes(Length)} @ {Formatting.Bytes(Offset)}" + (string.IsNullOrEmpty(Name) ? "" : $" \"{Name}\"");
}

/// <summary>A volume found by the Lost Partition Scan.</summary>
public sealed class LostPartition
{
    public ulong Offset { get; set; }
    public ulong Length { get; set; }
    public string Fs { get; set; } = "";
    public string Label { get; set; } = "";
    public string FoundBy { get; set; } = "";
    public bool InTable { get; set; }
    public int TableIndex { get; set; }
    public bool OverlapsTable { get; set; }
    public bool Truncated { get; set; }
    public string Evidence { get; set; } = "";

    [JsonIgnore] public string StateText =>
        InTable ? $"listed in the partition table (#{TableIndex})"
        : OverlapsTable ? "not in the table; overlaps a current partition (old volume or an image file inside it)"
        : "LOST: not in the partition table";

    /// <summary>Turns the finding into a partition that Quick Scan can open.</summary>
    public PartitionInfo ToPartition(int index) => new()
    {
        Index = index, Scheme = "LOST", Offset = Offset, Length = Length, Fs = Fs,
        Type = "Found by Lost Partition Scan (" + FoundBy + ")",
        Name = InTable ? "" : "lost",
        Aligned4k = Offset % 4096 == 0, AlignedPhysical = Offset % 512 == 0,
    };
}

public sealed class LostPartitionResult
{
    public List<LostPartition> Partitions { get; set; } = new();
    public bool Cancelled { get; set; }
}

public sealed class SourceInfo
{
    public string Path { get; set; } = "";
    public ulong Size { get; set; }
    public uint LogicalSector { get; set; }
    public uint PhysicalSector { get; set; }
    public bool IsDisk { get; set; }
    public long DiskNumber { get; set; }
    public List<PartitionInfo> Partitions { get; set; } = new();
    public List<string> Warnings { get; set; } = new();
}

public sealed class ExtentInfo
{
    public ulong Offset { get; set; }
    public ulong Length { get; set; }
    public bool Sparse { get; set; }
}

/// <summary>A file or directory found by a filesystem (Quick) scan.</summary>
public sealed class FsItem
{
    public ulong Index { get; set; }
    public ulong Id { get; set; }
    public string Name { get; set; } = "";
    public string Path { get; set; } = "";
    public bool IsDir { get; set; }
    public bool Deleted { get; set; }
    public ulong Size { get; set; }
    public long Created { get; set; }
    public long Modified { get; set; }
    public bool Compressed { get; set; }
    public bool Encrypted { get; set; }
    public bool AllocConflict { get; set; }
    /// <summary>Only the name survived: size and data location are unknown.</summary>
    public bool SizeUnknown { get; set; }
    /// <summary>NTFS alternate data stream ("file:stream").</summary>
    public bool Stream { get; set; }
    /// <summary>NTFS LZNT1 compression unit in bytes (0 = not compressed).</summary>
    public uint CompressionUnit { get; set; }
    public bool AssumedContiguous { get; set; }
    public bool Orphan { get; set; }
    public bool Resident { get; set; }
    public string Verification { get; set; } = "NotChecked";
    public string Note { get; set; } = "";
    public string Type { get; set; } = "";
    public int Confidence { get; set; }
    public string Status { get; set; } = "NOT_ANALYZED";
    public string Basis { get; set; } = "";
    public bool Analyzed { get; set; }
    public ulong DataBytes { get; set; }
    public ulong ZeroBytes { get; set; }
    public ulong UnreadableBytes { get; set; }
    public ulong MissingBytes { get; set; }
    public ulong SparseBytes { get; set; }
    public ulong ZeroRegions { get; set; }
    public long FirstZeroOffset { get; set; } = -1;
    public List<ExtentInfo> Extents { get; set; } = new();
    public ulong ExtentCount { get; set; }
}

public sealed class FsScanSummary
{
    public string Fs { get; set; } = "";
    public uint ClusterSize { get; set; }
    public ulong TotalClusters { get; set; }
    public string Label { get; set; } = "";
    public ulong Entries { get; set; }
    public ulong Deleted { get; set; }
    public ulong Emitted { get; set; }
    public bool Cancelled { get; set; }
    public List<string> Warnings { get; set; } = new();
}

/// <summary>A file found by signature carving (Deep scan).</summary>
public sealed class CarvedItem
{
    public ulong Id { get; set; }
    public string Type { get; set; } = "";
    public string Label { get; set; } = "";
    public ulong Offset { get; set; }
    public ulong Length { get; set; }
    public string Verification { get; set; } = "";
    public int Confidence { get; set; }
    public bool Fragmented { get; set; }
    public bool SizeEstimated { get; set; }
    public string Note { get; set; } = "";
    public string Sha256 { get; set; } = "";
    public long DuplicateOf { get; set; } = -1;
    public string Status { get; set; } = "NOT_ANALYZED";
    public int StatusConfidence { get; set; }
    public string Basis { get; set; } = "";
}

public sealed class CarveSummary
{
    public ulong Found { get; set; }
    public ulong BytesScanned { get; set; }
    public ulong NextOffset { get; set; }
    public ulong UnreadableSectors { get; set; }
    public bool Cancelled { get; set; }
}

public sealed class VerifyResult
{
    public string Verification { get; set; } = "";
    public int Confidence { get; set; }
    public string Note { get; set; } = "";
    public string Detected { get; set; } = "";
    public string Status { get; set; } = "NOT_ANALYZED";
    public string Basis { get; set; } = "";
    public bool Analyzed { get; set; }
    public ulong DataBytes { get; set; }
    public ulong ZeroBytes { get; set; }
    public ulong UnreadableBytes { get; set; }
    public ulong MissingBytes { get; set; }
    public ulong SparseBytes { get; set; }
    public ulong ZeroRegions { get; set; }
    public long FirstZeroOffset { get; set; } = -1;
}

public sealed class RecoverResult
{
    public bool Ok { get; set; }
    public string Error { get; set; } = "";
    public string Path { get; set; } = "";
    public ulong Bytes { get; set; }
    public ulong UnreadableBytes { get; set; }
    public string Sha256 { get; set; } = "";
    public bool HashVerified { get; set; }
    public string Verification { get; set; } = "";
    public string Note { get; set; } = "";
    public string Status { get; set; } = "NOT_ANALYZED";
    public ulong ZeroBytes { get; set; }
}

/// <summary>Evidence-based recovery statuses reported by the engine.</summary>
public static class RecoveryStatuses
{
    public const string NotAnalyzed = "NOT_ANALYZED";
    public const string Verified = "VERIFIED";
    public const string Partial = "PARTIALLY_RECOVERABLE";
    public const string Corrupted = "CORRUPTED";
    public const string ZeroFilled = "ZERO_FILLED";
    public const string MetadataOnly = "METADATA_ONLY";
    public const string Unrecoverable = "UNRECOVERABLE";

    public static readonly string[] All = { Verified, Partial, Corrupted, ZeroFilled, MetadataOnly, Unrecoverable, NotAnalyzed };

    public static string Display(string s) => s switch
    {
        Verified => "Verified",
        Partial => "Partially recoverable",
        Corrupted => "Corrupted",
        ZeroFilled => "Zero-filled (TRIM)",
        MetadataOnly => "Metadata only",
        Unrecoverable => "Unrecoverable",
        _ => "Not analyzed",
    };

    /// <summary>What the status means, in plain words (shown as a tooltip).</summary>
    public static string Explain(string s) => s switch
    {
        Verified => "All data is present and readable, and the file structure was validated.",
        Partial => "Real data is present, but some parts are zero-filled, unreadable, missing or reused. The recovered file will be incomplete.",
        Corrupted => "Data is present but failed content checks (damaged, fragmented or overwritten). It will probably not open correctly.",
        ZeroFilled => "Every data block reads as zeros. On an SSD this usually means TRIM erased it; the content is permanently gone.",
        MetadataOnly => "Only the name and size survive. There is no data location left to read.",
        Unrecoverable => "The data cannot be read or decoded (read errors, encryption or unsupported compression).",
        _ => "Only a quick header check was done. Run Verify (deep) to measure all of the file's data.",
    };

    /// <summary>Whether a file with this status may be selected for recovery.</summary>
    public static bool AllowsRecovery(string s) => s is Verified or Partial or NotAnalyzed;

    /// <summary>
    /// The engine status decides once it exists; only results without one
    /// (quick header checks, older saved sessions) fall back to the verdict.
    /// </summary>
    public static bool AllowsRecovery(string status, string verification) =>
        status == NotAnalyzed ? Formatting.IsRecoverable(verification) : AllowsRecovery(status);
}

public sealed class BadRange
{
    public ulong Offset { get; set; }
    public ulong Length { get; set; }
}

public sealed class ImageResult
{
    public string Status { get; set; } = "";
    public string Error { get; set; } = "";
    public ulong BytesDone { get; set; }
    public ulong Total { get; set; }
    public ulong BadBytes { get; set; }
    public string Sha256 { get; set; } = "";
    public string Map { get; set; } = "";
    public string Log { get; set; } = "";
    public List<BadRange> BadRanges { get; set; } = new();
}

public sealed class ImageVerifyResult
{
    public bool Ok { get; set; }
    public string Computed { get; set; } = "";
    public string Expected { get; set; } = "";
    public string Error { get; set; } = "";
}

public sealed class FileValidation
{
    public string Verification { get; set; } = "";
    public string Type { get; set; } = "";
    public ulong Length { get; set; }
    public int Confidence { get; set; }
    public string Note { get; set; } = "";
}

public static class EngineJson
{
    public static readonly JsonSerializerOptions Options = new()
    {
        PropertyNamingPolicy = JsonNamingPolicy.SnakeCaseLower,
        PropertyNameCaseInsensitive = true,
        NumberHandling = JsonNumberHandling.AllowReadingFromString,
    };

    public static T Parse<T>(string json) where T : new()
    {
        if (string.IsNullOrWhiteSpace(json)) return new T();
        return JsonSerializer.Deserialize<T>(json, Options) ?? new T();
    }
}
