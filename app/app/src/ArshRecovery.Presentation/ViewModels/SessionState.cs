using System.Collections.ObjectModel;
using ArshRecovery.Core;
using ArshRecovery.Core.Interop;
using ArshRecovery.Core.Models;
using ArshRecovery.Core.Services;
using ArshRecovery.Presentation.Mvvm;

namespace ArshRecovery.Presentation.ViewModels;

/// <summary>A row in the results list: either a filesystem entry or a carved file.</summary>
public sealed class ResultItem : ObservableObject
{
    private bool _selected;
    private string _verification;
    private string _note;
    private int _confidence;
    private string _recStatus;
    private string _basis;
    private AvailabilityData? _avail;

    public FsItem? Fs { get; }
    public CarvedItem? Carved { get; }

    public ResultItem(FsItem fs)
    {
        Fs = fs;
        _verification = fs.Verification;
        _note = fs.Note;
        _recStatus = string.IsNullOrEmpty(fs.Status) ? RecoveryStatuses.NotAnalyzed : fs.Status;
        _basis = fs.Basis;
        _confidence = fs.Analyzed || _recStatus != RecoveryStatuses.NotAnalyzed ? fs.Confidence : 0;
        if (fs.Analyzed) _avail = AvailabilityData.From(fs.Size, fs.DataBytes, fs.ZeroBytes, fs.UnreadableBytes, fs.MissingBytes, fs.SparseBytes, fs.ZeroRegions, fs.FirstZeroOffset);
    }

    public ResultItem(CarvedItem c)
    {
        Carved = c;
        _verification = c.Verification;
        _note = c.Note;
        _recStatus = string.IsNullOrEmpty(c.Status) ? RecoveryStatuses.NotAnalyzed : c.Status;
        _basis = c.Basis;
        // Results saved before statuses existed carry only the validator's confidence.
        _confidence = _recStatus == RecoveryStatuses.NotAnalyzed ? c.Confidence : c.StatusConfidence;
    }

    /// <summary>Applies a full (deep) verification measured by the engine.</summary>
    public void ApplyVerification(VerifyResult v)
    {
        _recStatus = string.IsNullOrEmpty(v.Status) ? RecoveryStatuses.NotAnalyzed : v.Status;
        _basis = v.Basis;
        _avail = v.Analyzed ? AvailabilityData.From(Size, v.DataBytes, v.ZeroBytes, v.UnreadableBytes, v.MissingBytes, v.SparseBytes, v.ZeroRegions, v.FirstZeroOffset) : null;
        if (!string.IsNullOrEmpty(v.Note)) _note = v.Note;
        Confidence = v.Confidence;
        foreach (var n in new[] { nameof(Note), nameof(RecoveryStatus), nameof(RecoveryStatusText), nameof(StatusExplanation), nameof(Basis),
                                  nameof(Availability), nameof(DataAvailableText), nameof(ConfidenceText), nameof(IsAnalyzed) })
            OnPropertyChanged(n);
        Verification = v.Verification; // last: re-evaluates IsRecoverable and unticks if needed
        OnPropertyChanged(nameof(IsRecoverable));
        OnPropertyChanged(nameof(SelectionHint));
        if (!IsRecoverable && _selected) IsSelected = false;
    }

    /// <summary>Raised when the recovery checkbox of this item changes (item, new value).</summary>
    public event Action<ResultItem, bool>? SelectionChanged;

    /// <summary>
    /// Ticked for recovery. Only genuinely recoverable files can be selected:
    /// setting true on a TRIM-zeroed / overwritten / unsupported item is ignored.
    /// </summary>
    public bool IsSelected
    {
        get => _selected;
        set
        {
            if (value && !IsRecoverable) value = false;
            if (SetProperty(ref _selected, value)) SelectionChanged?.Invoke(this, value);
        }
    }

    public void Toggle() => IsSelected = !IsSelected;
    public string Name => Fs?.Name ?? RecoveryQueue.CarvedFileName(Carved!);
    public string Path => Fs?.Path ?? $"Deep scan \\ {Carved!.Label}";
    public string Folder => Fs is null ? "Deep scan" : (System.IO.Path.GetDirectoryName(Fs.Path.Replace('\\', '/'))?.Replace('/', '\\') ?? "\\");
    public string Type => (Fs?.Type ?? Carved!.Type) is { Length: > 0 } t ? t : "other";
    public ulong Size => Fs?.Size ?? Carved!.Length;
    public string SizeText => Fs?.SizeUnknown == true ? "unknown" : Formatting.Bytes(Size);
    public bool IsDir => Fs?.IsDir ?? false;
    public bool Deleted => Fs?.Deleted ?? true;
    public string Origin => Fs is not null ? "Filesystem" : "Deep scan";
    public string Modified => Fs is null ? "" : Formatting.UnixTime(Fs.Modified);
    public long ModifiedUnix => Fs?.Modified ?? 0;
    public bool Fragmented => Carved?.Fragmented ?? false;
    public bool Duplicate => Carved is { DuplicateOf: > 0 };
    public string Status => Fs is null ? "Found by signature" : Fs.Deleted ? "Deleted" : "Existing";

    public string Verification
    {
        get => _verification;
        set
        {
            if (!SetProperty(ref _verification, value)) return;
            OnPropertyChanged(nameof(VerificationText));
            OnPropertyChanged(nameof(IsRecoverable));
            OnPropertyChanged(nameof(SelectionHint));
            if (!IsRecoverable && _selected) IsSelected = false; // e.g. deep verification found TRIM zeros
        }
    }
    public string VerificationText => Formatting.VerificationText(_verification);
    public string Note { get => _note; set => SetProperty(ref _note, value); }
    public int Confidence { get => _confidence; set { if (SetProperty(ref _confidence, value)) OnPropertyChanged(nameof(ConfidenceText)); } }

    /// <summary>Engine status: VERIFIED, PARTIALLY_RECOVERABLE, CORRUPTED, ZERO_FILLED, METADATA_ONLY, UNRECOVERABLE or NOT_ANALYZED.</summary>
    public string RecoveryStatus => _recStatus;
    public string RecoveryStatusText => RecoveryStatuses.Display(_recStatus);
    public string StatusExplanation => RecoveryStatuses.Explain(_recStatus) + (string.IsNullOrEmpty(_basis) ? "" : "\nEvidence: " + _basis);
    public string Basis => _basis;
    public bool IsAnalyzed => _avail is not null;
    public AvailabilityData? Availability => _avail;
    /// <summary>Measured share of real (non-zero, readable) data, e.g. "75% (6 KB of 8 KB)".</summary>
    public string DataAvailableText => _avail is null
        ? (_recStatus == RecoveryStatuses.ZeroFilled ? "0% (sampled)" : _recStatus == RecoveryStatuses.MetadataOnly ? "0%" : "not measured")
        : _avail.PresentText;
    public string ConfidenceText => _recStatus == RecoveryStatuses.NotAnalyzed && Fs is not null ? "not measured" : $"{_confidence} %";

    public bool IsRecoverable => !IsDir && RecoveryStatuses.AllowsRecovery(_recStatus, _verification);
    public string SelectionHint => IsRecoverable ? "Select for recovery"
        : "Not recoverable: " + (_recStatus != RecoveryStatuses.NotAnalyzed ? RecoveryStatusText : VerificationText);

    public string Category => CategoryOf(Type);

    public static string CategoryOf(string type) => type switch
    {
        "jpg" or "png" or "gif" or "bmp" or "tif" => "Images",
        "pdf" or "doc" or "docx" or "xls" or "xlsx" or "ppt" or "pptx" or "txt" or "ole" => "Documents",
        "mp4" or "mov" or "avi" or "mkv" => "Video",
        "mp3" or "wav" => "Audio",
        "zip" or "rar" or "7z" => "Archives",
        _ => "Other",
    };
}

/// <summary>Measured data availability of one file (all values from the engine).</summary>
public sealed record AvailabilityData(ulong Size, ulong DataBytes, ulong ZeroBytes, ulong UnreadableBytes, ulong MissingBytes,
                                      ulong SparseBytes, ulong ZeroRegions, long FirstZeroOffset)
{
    public static AvailabilityData From(ulong size, ulong data, ulong zero, ulong unreadable, ulong missing, ulong sparse, ulong regions, long firstZero)
        => new(size, data, zero, unreadable, missing, sparse, regions, firstZero);

    public ulong PresentBytes => DataBytes + SparseBytes;
    public static string Percent(ulong part, ulong whole)
    {
        if (whole == 0) return "100%";
        double p = 100.0 * part / whole;
        return p > 0 && p < 1 ? p.ToString("0.0", System.Globalization.CultureInfo.InvariantCulture) + "%" : Math.Round(p).ToString(System.Globalization.CultureInfo.InvariantCulture) + "%";
    }
    public string PresentText => $"{Percent(PresentBytes, Size)} ({Formatting.Bytes(PresentBytes)} of {Formatting.Bytes(Size)})";
    public string ZeroText => $"{Formatting.Bytes(ZeroBytes)} ({Percent(ZeroBytes, Size)}) in {ZeroRegions} region(s)"
                              + (FirstZeroOffset >= 0 ? $", first at offset {FirstZeroOffset:N0}" : "");
    public string UnreadableText => $"{Formatting.Bytes(UnreadableBytes)} ({Percent(UnreadableBytes, Size)})";
    public string MissingText => $"{Formatting.Bytes(MissingBytes)} ({Percent(MissingBytes, Size)})";
    public string SparseText => $"{Formatting.Bytes(SparseBytes)} (never written; legitimately empty)";
}

/// <summary>State shared between screens: the open source and the current results.</summary>
public sealed class SessionState : ObservableObject, IDisposable
{
    private DiskSource? _source;
    private DiskInfo? _disk;
    private PartitionInfo? _partition;
    private FsScanSession? _fsSession;
    private ResultItem? _selectedResult;
    private string _status = "No source selected";
    private bool _sourceLost;

    public DiskSource? Source { get => _source; private set { if (SetProperty(ref _source, value)) { OnPropertyChanged(nameof(HasSource)); OnPropertyChanged(nameof(SourceTitle)); } } }
    public DiskInfo? Disk { get => _disk; private set => SetProperty(ref _disk, value); }
    public bool HasSource => _source is not null;
    public bool SourceIsImage => _source is not null && _disk is null;
    public string SourceTitle => _source is null ? "No source" : _disk?.DisplayName ?? System.IO.Path.GetFileName(_source.Path);
    public PartitionInfo? SelectedPartition { get => _partition; set => SetProperty(ref _partition, value); }
    public FsScanSession? FsSession { get => _fsSession; set { _fsSession?.Dispose(); SetProperty(ref _fsSession, value); } }
    public ObservableCollection<ResultItem> Results { get; } = new();
    public ResultItem? SelectedResult { get => _selectedResult; set => SetProperty(ref _selectedResult, value); }
    public string Status { get => _status; set => SetProperty(ref _status, value); }
    public bool SourceLost { get => _sourceLost; set => SetProperty(ref _sourceLost, value); }

    /// <summary>Jobs waiting in the Recovery Manager.</summary>
    public ObservableCollection<RecoveryJob> Queue { get; } = new();

    public event Action? SourceChanged;
    public event Action<IReadOnlyList<ResultItem>>? QueueRequested;

    public void OpenSource(string path, DiskInfo? disk, bool consent)
    {
        var src = DiskSource.Open(path, consent);
        Close();
        Disk = disk;
        Source = src;
        SourceLost = false;
        Status = $"Source opened read-only: {SourceTitle} ({Formatting.Bytes(src.Info.Size)})";
        SelectedPartition = src.Info.Partitions.FirstOrDefault(p => p.Fs is "NTFS" or "FAT32" or "exFAT" or "FAT16" or "FAT12" or "ext4" or "HFS+") ?? src.Info.Partitions.FirstOrDefault();
        SourceChanged?.Invoke();
    }

    public void Close()
    {
        FsSession = null;
        Results.Clear();
        Queue.Clear();
        SelectedResult = null;
        SelectedPartition = null;
        _source?.Dispose();
        Source = null;
        Disk = null;
        Status = "No source selected";
        SourceChanged?.Invoke();
    }

    /// <summary>Mount points belonging to the source disk (for destination checks).</summary>
    public IEnumerable<string> SourceMountPoints => _disk?.Volumes.Select(v => v.Mount).Where(m => !string.IsNullOrEmpty(m)) ?? [];

    public void RequestQueue(IReadOnlyList<ResultItem> items) => QueueRequested?.Invoke(items);

    public void Dispose() => Close();
}
