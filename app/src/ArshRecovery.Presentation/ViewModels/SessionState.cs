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

    public FsItem? Fs { get; }
    public CarvedItem? Carved { get; }

    public ResultItem(FsItem fs)
    {
        Fs = fs;
        _verification = fs.Verification;
        _note = fs.Note;
        _confidence = fs.Deleted ? (fs.AllocConflict ? 25 : 60) : 100;
    }

    public ResultItem(CarvedItem c)
    {
        Carved = c;
        _verification = c.Verification;
        _note = c.Note;
        _confidence = c.Confidence;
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
    public string SizeText => Formatting.Bytes(Size);
    public bool IsDir => Fs?.IsDir ?? false;
    public bool Deleted => Fs?.Deleted ?? true;
    public string Origin => Fs is not null ? "Filesystem" : "Deep scan";
    public string Modified => Fs is null ? "" : Formatting.UnixTime(Fs.Modified);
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
    public int Confidence { get => _confidence; set => SetProperty(ref _confidence, value); }
    public bool IsRecoverable => !IsDir && Formatting.IsRecoverable(_verification);
    public string SelectionHint => IsRecoverable ? "Select for recovery" : "Not recoverable: " + VerificationText;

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
        SelectedPartition = src.Info.Partitions.FirstOrDefault(p => p.Fs is "NTFS" or "FAT32" or "exFAT") ?? src.Info.Partitions.FirstOrDefault();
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
