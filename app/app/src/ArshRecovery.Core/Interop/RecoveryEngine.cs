using System.Runtime.InteropServices;
using System.Text.Json;
using ArshRecovery.Core.Models;

namespace ArshRecovery.Core.Interop;

/// <summary>Progress report from a long-running engine operation.</summary>
public readonly record struct EngineProgress(ulong Done, ulong Total)
{
    public double Fraction => Total == 0 ? 0 : Math.Min(1.0, (double)Done / Total);
}

/// <summary>Static entry points that do not need an open source.</summary>
public static class RecoveryEngine
{
    public static string Version => Marshal.PtrToStringUTF8(NativeMethods.arsh_version()) ?? "";

    public static IReadOnlyList<DiskInfo> ListDisks()
    {
        int rc = NativeMethods.arsh_list_disks(out IntPtr p);
        string json = NativeMethods.TakeString(p);
        if (rc != NativeMethods.ARSH_OK) throw EngineException.FromCode(rc, json);
        return JsonSerializer.Deserialize<List<DiskInfo>>(json, EngineJson.Options) ?? new();
    }

    public static ImageVerifyResult VerifyImage(string imagePath, IProgress<EngineProgress>? progress, CancellationToken ct)
    {
        using var cb = new CallbackScope(progress, null, ct);
        int rc = NativeMethods.arsh_image_verify(imagePath, cb.Progress, IntPtr.Zero, out IntPtr p);
        string json = NativeMethods.TakeString(p);
        if (rc == NativeMethods.ARSH_E_CANCELLED) throw new OperationCanceledException(ct);
        var r = EngineJson.Parse<ImageVerifyResult>(json);
        if (rc != NativeMethods.ARSH_OK && string.IsNullOrEmpty(r.Error)) r.Error = EngineException.TryMessage(json) ?? $"error {rc}";
        return r;
    }

    public static FileValidation ValidateFile(string path)
    {
        int rc = NativeMethods.arsh_validate_file(path, out IntPtr p);
        string json = NativeMethods.TakeString(p);
        if (rc != NativeMethods.ARSH_OK) throw EngineException.FromCode(rc, json);
        return EngineJson.Parse<FileValidation>(json);
    }
}

/// <summary>
/// Keeps native callback delegates alive for the duration of a call and maps
/// cancellation tokens onto the engine's "return 0 to cancel" convention.
/// </summary>
internal sealed class CallbackScope : IDisposable
{
    public readonly NativeMethods.ProgressCallback Progress;
    public readonly NativeMethods.ItemCallback? Item;
    private readonly IProgress<EngineProgress>? _progress;
    private readonly Action<string>? _onItem;
    private readonly CancellationToken _ct;
    private long _lastReport;
    public Exception? CallbackError { get; private set; }

    public CallbackScope(IProgress<EngineProgress>? progress, Action<string>? onItem, CancellationToken ct)
    {
        _progress = progress;
        _onItem = onItem;
        _ct = ct;
        Progress = OnProgress;
        Item = onItem is null ? null : OnItem;
    }

    private int OnProgress(IntPtr user, ulong done, ulong total)
    {
        // Throttle UI updates to ~20 per second.
        long now = Environment.TickCount64;
        if (_progress is not null && (now - _lastReport >= 50 || done >= total))
        {
            _lastReport = now;
            _progress.Report(new EngineProgress(done, total));
        }
        return _ct.IsCancellationRequested || CallbackError is not null ? 0 : 1;
    }

    private void OnItem(IntPtr user, IntPtr json)
    {
        // Exceptions must never cross into native code.
        try { _onItem!(Marshal.PtrToStringUTF8(json) ?? "{}"); }
        catch (Exception ex) { CallbackError ??= ex; }
    }

    public void Dispose()
    {
        GC.KeepAlive(Progress);
        GC.KeepAlive(Item);
    }
}

/// <summary>A disk, volume or image opened strictly read-only by the engine.</summary>
public sealed class DiskSource : IDisposable
{
    private readonly SourceSafeHandle _h;
    public string Path { get; }
    public SourceInfo Info { get; }

    private DiskSource(SourceSafeHandle h, string path)
    {
        _h = h;
        Path = path;
        int rc = NativeMethods.arsh_source_info(_h, out IntPtr p);
        string json = NativeMethods.TakeString(p);
        if (rc != NativeMethods.ARSH_OK) throw EngineException.FromCode(rc, json);
        Info = EngineJson.Parse<SourceInfo>(json);
    }

    /// <summary>
    /// Opens a source. <paramref name="userConsented"/> must reflect an explicit
    /// confirmation by the user; the engine refuses raw disks without it.
    /// </summary>
    public static DiskSource Open(string path, bool userConsented)
    {
        uint flags = userConsented ? NativeMethods.ARSH_OPEN_CONSENT_GIVEN : 0;
        int rc = NativeMethods.arsh_open(path, flags, out SourceSafeHandle h, out IntPtr err);
        string json = NativeMethods.TakeString(err);
        if (rc != NativeMethods.ARSH_OK || h.IsInvalid)
        {
            h.Dispose();
            throw EngineException.FromCode(rc == 0 ? NativeMethods.ARSH_E_IO : rc, json);
        }
        return new DiskSource(h, path);
    }

    public byte[] Read(ulong offset, int count)
    {
        if (count <= 0 || count > 16 << 20) throw new ArgumentOutOfRangeException(nameof(count));
        var buf = new byte[count];
        int rc = NativeMethods.arsh_read(_h, offset, buf, (uint)count, out uint read);
        if (rc != NativeMethods.ARSH_OK) throw EngineException.FromCode(rc, "");
        Array.Resize(ref buf, (int)read);
        return buf;
    }

    public FsScanSession QuickScan(ulong volumeOffset, ulong volumeLength, bool deletedOnly, bool quickVerify,
        IProgress<EngineProgress>? progress, Action<FsItem>? onItem, CancellationToken ct)
    {
        uint flags = (deletedOnly ? NativeMethods.ARSH_SCAN_DELETED_ONLY : 0) | (quickVerify ? NativeMethods.ARSH_SCAN_QUICK_VERIFY : 0);
        using var cb = new CallbackScope(progress, onItem is null ? null : j => onItem(EngineJson.Parse<FsItem>(j)), ct);
        int rc = NativeMethods.arsh_fs_scan(_h, volumeOffset, volumeLength, flags, cb.Progress, cb.Item, IntPtr.Zero,
            out ScanSafeHandle scan, out IntPtr p);
        string json = NativeMethods.TakeString(p);
        if (cb.CallbackError is not null) { scan.Dispose(); throw cb.CallbackError; }
        if (rc == NativeMethods.ARSH_E_CANCELLED) { scan.Dispose(); throw new OperationCanceledException(ct); }
        if (rc != NativeMethods.ARSH_OK || scan.IsInvalid) { scan.Dispose(); throw EngineException.FromCode(rc, json); }
        return new FsScanSession(scan, this, EngineJson.Parse<FsScanSummary>(json));
    }

    /// <summary>
    /// Lost Partition Scan: reads the whole source (read-only) looking for NTFS, FAT12/16/32
    /// and exFAT boot sectors and their backups. Only volumes whose metadata checks out are returned.
    /// </summary>
    public LostPartitionResult FindLostPartitions(ulong start, ulong end, IProgress<EngineProgress>? progress, CancellationToken ct)
    {
        using var cb = new CallbackScope(progress, null, ct);
        int rc = NativeMethods.arsh_find_partitions(_h, start, end, cb.Progress, IntPtr.Zero, out IntPtr p);
        string json = NativeMethods.TakeString(p);
        if (cb.CallbackError is not null) throw cb.CallbackError;
        if (rc == NativeMethods.ARSH_E_CANCELLED) throw new OperationCanceledException(ct);
        if (rc != NativeMethods.ARSH_OK) throw EngineException.FromCode(rc, json);
        return EngineJson.Parse<LostPartitionResult>(json);
    }

    public CarveSummary DeepScan(DeepScanOptions options, IProgress<EngineProgress>? progress, Action<CarvedItem>? onFound,
        CancellationToken ct)
    {
        using var cb = new CallbackScope(progress, onFound is null ? null : j => onFound(EngineJson.Parse<CarvedItem>(j)), ct);
        int rc = NativeMethods.arsh_carve(_h, options.ToJson(), cb.Progress, cb.Item, IntPtr.Zero, out IntPtr p);
        string json = NativeMethods.TakeString(p);
        if (cb.CallbackError is not null) throw cb.CallbackError;
        // Cancellation is a normal outcome here: the summary carries next_offset for resume.
        if (rc != NativeMethods.ARSH_OK && rc != NativeMethods.ARSH_E_CANCELLED) throw EngineException.FromCode(rc, json);
        return EngineJson.Parse<CarveSummary>(json);
    }

    public RecoverResult RecoverCarved(CarvedItem item, string destDir, string fileName, IProgress<EngineProgress>? progress,
        CancellationToken ct)
    {
        using var cb = new CallbackScope(progress, null, ct);
        int rc = NativeMethods.arsh_carve_recover(_h, item.Offset, item.Length, item.Type, destDir, fileName, cb.Progress,
            IntPtr.Zero, out IntPtr p);
        string json = NativeMethods.TakeString(p);
        return FinishRecover(rc, json, ct);
    }

    internal static RecoverResult FinishRecover(int rc, string json, CancellationToken ct)
    {
        if (rc == NativeMethods.ARSH_E_CANCELLED) throw new OperationCanceledException(ct);
        if (rc == NativeMethods.ARSH_E_DEVICE_REMOVED || rc == NativeMethods.ARSH_E_SAME_DISK || rc == NativeMethods.ARSH_E_INVALID_ARG)
            throw EngineException.FromCode(rc, json);
        var r = EngineJson.Parse<RecoverResult>(json);
        if (rc != NativeMethods.ARSH_OK && string.IsNullOrEmpty(r.Error)) r.Error = EngineException.TryMessage(json) ?? $"error {rc}";
        return r;
    }

    /// <summary>Throws <see cref="SameDiskDestinationException"/> if destDir is on the source disk.</summary>
    public void CheckDestination(string destDir)
    {
        int rc = NativeMethods.arsh_check_destination(_h, destDir, out IntPtr p);
        string json = NativeMethods.TakeString(p);
        if (rc != NativeMethods.ARSH_OK) throw EngineException.FromCode(rc, json);
    }

    public ImageResult CreateImage(string imagePath, ImageOptions options, IProgress<EngineProgress>? progress, CancellationToken ct)
    {
        using var cb = new CallbackScope(progress, null, ct);
        int rc = NativeMethods.arsh_image_create(_h, imagePath, options.ToJson(), cb.Progress, IntPtr.Zero, out IntPtr p);
        string json = NativeMethods.TakeString(p);
        if (rc == NativeMethods.ARSH_E_SAME_DISK || rc == NativeMethods.ARSH_E_INVALID_ARG) throw EngineException.FromCode(rc, json);
        var r = EngineJson.Parse<ImageResult>(json);
        if (rc != NativeMethods.ARSH_OK && string.IsNullOrEmpty(r.Error) && r.Status != "paused")
            r.Error = EngineException.TryMessage(json) ?? $"error {rc}";
        return r;
    }

    internal SourceSafeHandle Handle => _h;

    public void Dispose() => _h.Dispose();
}

/// <summary>Results of a filesystem scan; keeps the native entry table alive.</summary>
public sealed class FsScanSession : IDisposable
{
    private readonly ScanSafeHandle _h;
    public DiskSource Source { get; }
    public FsScanSummary Summary { get; }

    internal FsScanSession(ScanSafeHandle h, DiskSource src, FsScanSummary summary)
    {
        _h = h;
        Source = src;
        Summary = summary;
    }

    public VerifyResult Verify(ulong index, bool deep)
    {
        int rc = NativeMethods.arsh_fs_verify(_h, index, deep ? 1 : 0, out IntPtr p);
        string json = NativeMethods.TakeString(p);
        if (rc != NativeMethods.ARSH_OK) throw EngineException.FromCode(rc, json);
        return EngineJson.Parse<VerifyResult>(json);
    }

    public byte[] Read(ulong index, ulong offset, int count)
    {
        if (count <= 0 || count > 16 << 20) throw new ArgumentOutOfRangeException(nameof(count));
        var buf = new byte[count];
        int rc = NativeMethods.arsh_fs_read(_h, index, offset, buf, (uint)count, out uint read);
        if (rc != NativeMethods.ARSH_OK) throw EngineException.FromCode(rc, "");
        Array.Resize(ref buf, (int)read);
        return buf;
    }

    public RecoverResult Recover(ulong index, string destDir, string? fileName, IProgress<EngineProgress>? progress, CancellationToken ct)
    {
        using var cb = new CallbackScope(progress, null, ct);
        int rc = NativeMethods.arsh_fs_recover(_h, index, destDir, fileName, cb.Progress, IntPtr.Zero, out IntPtr p);
        string json = NativeMethods.TakeString(p);
        return DiskSource.FinishRecover(rc, json, ct);
    }

    public void Dispose() => _h.Dispose();
}

public sealed class DeepScanOptions
{
    public ulong Start { get; set; }
    public ulong End { get; set; }
    public uint Alignment { get; set; } = 512;
    public bool IncludeText { get; set; }
    public List<string> Types { get; set; } = new();

    public string ToJson()
    {
        var d = new Dictionary<string, object>
        {
            ["start"] = Start,
            ["end"] = End,
            ["alignment"] = Alignment,
            ["text"] = IncludeText,
        };
        if (Types.Count > 0) d["types"] = string.Join(",", Types);
        return JsonSerializer.Serialize(d);
    }
}

public sealed class ImageOptions
{
    public uint BlockSize { get; set; } = 1 << 20;
    public uint Retries { get; set; } = 1;
    public bool Resume { get; set; } = true;

    public string ToJson() => JsonSerializer.Serialize(new Dictionary<string, object>
    {
        ["block_size"] = BlockSize,
        ["retries"] = Retries,
        ["resume"] = Resume,
    });
}
