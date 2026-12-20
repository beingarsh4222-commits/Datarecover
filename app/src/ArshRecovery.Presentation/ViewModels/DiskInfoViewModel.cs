using System.Collections.ObjectModel;
using ArshRecovery.Core;
using ArshRecovery.Core.Models;
using ArshRecovery.Presentation.Mvvm;

namespace ArshRecovery.Presentation.ViewModels;

public sealed record InfoRow(string Label, string Value);

public sealed class DiskInfoViewModel : PageViewModel
{
    public override string Key => "DiskInfo";
    public override string Title => "Disk Information";
    public override string Icon => "\uE946";

    public ObservableCollection<InfoRow> Properties { get; } = new();
    public ObservableCollection<PartitionInfo> Partitions { get; } = new();
    public ObservableCollection<string> Warnings { get; } = new();
    public bool HasSource => Session.HasSource;

    public RelayCommand QuickScanCommand { get; }
    public RelayCommand DeepScanCommand { get; }
    public RelayCommand ImageCommand { get; }

    public DiskInfoViewModel(MainViewModel shell) : base(shell)
    {
        QuickScanCommand = new RelayCommand(() => Shell.Navigate("QuickScan"), () => Session.HasSource);
        DeepScanCommand = new RelayCommand(() => Shell.Navigate("DeepScan"), () => Session.HasSource);
        ImageCommand = new RelayCommand(() => Shell.Navigate("Imaging"), () => Session.HasSource && !Session.SourceIsImage);
        Session.SourceChanged += Load;
    }

    public override void OnNavigatedTo() => Load();

    public void Load()
    {
        Properties.Clear(); Partitions.Clear(); Warnings.Clear();
        OnPropertyChanged(nameof(HasSource));
        QuickScanCommand.Raise(); DeepScanCommand.Raise(); ImageCommand.Raise();
        if (Session.Source is not { } src) return;
        var i = src.Info;
        var d = Session.Disk;
        if (d is not null)
        {
            Properties.Add(new("Model", d.Model));
            Properties.Add(new("Serial number", string.IsNullOrEmpty(d.Serial) ? "-" : d.Serial));
            Properties.Add(new("Interface", d.Bus));
            Properties.Add(new("Media", d.Ssd ? "Solid-state drive (SSD)" : "Rotational / unknown"));
            Properties.Add(new("TRIM", d.Trim ? "Enabled" : "Not reported"));
            Properties.Add(new("Removable / external", d.External ? "Yes" : "No"));
        }
        else Properties.Add(new("Source", "Disk image file (read-only)"));
        Properties.Add(new("Path", i.Path));
        Properties.Add(new("Capacity", $"{Formatting.Bytes(i.Size)} ({i.Size:N0} bytes)"));
        Properties.Add(new("Logical sector size", $"{i.LogicalSector} bytes"));
        Properties.Add(new("Physical sector size", $"{i.PhysicalSector} bytes"));
        Properties.Add(new("Sectors", (i.LogicalSector == 0 ? 0 : i.Size / i.LogicalSector).ToString("N0")));
        Properties.Add(new("Partition scheme", i.Partitions.FirstOrDefault()?.Scheme ?? "None detected"));
        foreach (var p in i.Partitions) Partitions.Add(p);
        foreach (var w in i.Warnings) Warnings.Add(w);
        if (d is { Ssd: true } || d is { Trim: true })
            Warnings.Add("This is an SSD with TRIM: deleted files are often erased by the drive itself and cannot be recovered. Scan now and avoid writing to the drive.");
        if (d is { System: true })
            Warnings.Add("This disk holds the running Windows installation. Windows keeps writing to it, which can overwrite deleted data.");
        foreach (var p in i.Partitions)
        {
            if (p.Fs == "BitLocker") Warnings.Add($"Partition #{p.Index} is BitLocker-encrypted. Unlock it in Windows first; raw encrypted data cannot be recovered.");
            if (!p.AlignedPhysical) Warnings.Add($"Partition #{p.Index} is not aligned to the {i.PhysicalSector}-byte physical sector size.");
        }
    }
}
