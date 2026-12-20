using System.Collections.ObjectModel;
using ArshRecovery.Core;
using ArshRecovery.Core.Interop;
using ArshRecovery.Core.Services;
using ArshRecovery.Presentation.Mvvm;

namespace ArshRecovery.Presentation.ViewModels;

public sealed class FilePreviewViewModel : PageViewModel
{
    public override string Key => "Preview";
    public override string Title => "File Preview";
    public override string Icon => "\uE8A1";

    private ResultItem? _item;
    private PreviewData? _preview;
    private string _info = "Select a file in Scan Results to preview it.";

    public ResultItem? Item { get => _item; set { SetProperty(ref _item, value); OnPropertyChanged(nameof(HasItem)); } }
    public bool HasItem => _item is not null;
    public PreviewData? Preview
    {
        get => _preview;
        set
        {
            SetProperty(ref _preview, value);
            OnPropertyChanged(nameof(ImageBytes)); OnPropertyChanged(nameof(TextContent));
            OnPropertyChanged(nameof(IsImage)); OnPropertyChanged(nameof(IsText));
        }
    }
    public byte[]? ImageBytes => _preview?.Kind == PreviewKind.Image ? _preview.Bytes : null;
    public string TextContent => _preview?.Kind is PreviewKind.Text or PreviewKind.Hex ? _preview.Text : "";
    public bool IsImage => _preview?.Kind == PreviewKind.Image;
    public bool IsText => _preview?.Kind is PreviewKind.Text or PreviewKind.Hex;
    public string InfoText { get => _info; set => SetProperty(ref _info, value); }
    public ObservableCollection<InfoRow> Metadata { get; } = new();

    public AsyncCommand LoadCommand { get; }
    public AsyncCommand VerifyCommand { get; }
    public RelayCommand RecoverCommand { get; }

    public FilePreviewViewModel(MainViewModel shell) : base(shell)
    {
        LoadCommand = new AsyncCommand(LoadAsync, onError: HandleError);
        VerifyCommand = new AsyncCommand(VerifyAsync, () => Item?.Fs is not null && Session.FsSession is not null, HandleError);
        RecoverCommand = new RelayCommand(() => { if (Item is not null) Session.RequestQueue([Item]); }, () => Item is { IsRecoverable: true });
    }

    public override void OnNavigatedTo()
    {
        Item = Session.SelectedResult;
        VerifyCommand.Raise(); RecoverCommand.Raise();
        _ = LoadCommand.ExecuteAsync();
    }

    internal async Task LoadAsync(CancellationToken ct)
    {
        Error = "";
        Preview = null;
        Metadata.Clear();
        if (Item is not { } it || it.IsDir) { InfoText = "Select a file in Scan Results to preview it."; return; }
        Metadata.Add(new("Name", it.Name));
        Metadata.Add(new("Location", it.Path));
        Metadata.Add(new("Size", $"{it.SizeText} ({it.Size:N0} bytes)"));
        Metadata.Add(new("Origin", it.Origin));
        Metadata.Add(new("Status", it.Status));
        if (it.Fs is { } f)
        {
            if (f.Modified > 0) Metadata.Add(new("Modified", Formatting.UnixTime(f.Modified)));
            Metadata.Add(new("Data extents", f.Resident ? "resident in MFT record" : $"{f.ExtentCount} extent(s)"));
            if (f.AssumedContiguous) Metadata.Add(new("Cluster map", "reconstructed (contiguous assumption)"));
        }
        if (it.Carved is { } c)
        {
            Metadata.Add(new("Disk offset", $"0x{c.Offset:X} ({c.Offset:N0})"));
            Metadata.Add(new("Confidence", $"{c.Confidence}%"));
            if (c.Fragmented) Metadata.Add(new("Fragmentation", "suspected: the result may be incomplete"));
            if (c.SizeEstimated) Metadata.Add(new("Size", "estimated (no end marker found)"));
            if (!string.IsNullOrEmpty(c.Sha256)) Metadata.Add(new("SHA-256", c.Sha256));
        }
        Metadata.Add(new("Verification", it.VerificationText));
        if (!string.IsNullOrEmpty(it.Note)) Metadata.Add(new("Notes", it.Note));

        int max = Math.Max(64, Services.Settings.PreviewMaxKb) * 1024;
        int want = (int)Math.Min((ulong)max, it.Size);
        if (want == 0) { InfoText = "Empty file."; return; }
        byte[] bytes = await Task.Run(() =>
            it.Fs is not null
                ? (Session.FsSession ?? throw new InvalidOperationException("Scan session closed")).Read(it.Fs.Index, 0, want)
                : (Session.Source ?? throw new InvalidOperationException("Source closed")).Read(it.Carved!.Offset, want), ct);
        Preview = PreviewService.Build(it.Type, bytes, it.Size);
        InfoText = Preview.Kind switch
        {
            PreviewKind.Image => "Image preview (decoded in memory; the file is not opened or executed).",
            PreviewKind.Text => Preview.Truncated ? "Text preview (first part of the file)." : "Text preview.",
            _ => $"Hex view of the first {Formatting.Bytes((ulong)Math.Min(bytes.Length, 65536))}." +
                 (PreviewService.KindFor(it.Type) == PreviewKind.Image ? " Image too large for full preview." : ""),
        };
    }

    private async Task VerifyAsync(CancellationToken ct)
    {
        if (Item?.Fs is not { } f || Session.FsSession is not { } s) return;
        var v = await Task.Run(() => s.Verify(f.Index, deep: true), ct);
        Item.Verification = v.Verification;
        Item.Confidence = v.Confidence;
        if (!string.IsNullOrEmpty(v.Note)) Item.Note = v.Note;
        RecoverCommand.Raise();
        await LoadAsync(ct);
    }
}
