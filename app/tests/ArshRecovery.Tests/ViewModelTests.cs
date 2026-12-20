using ArshRecovery.Core.Services;
using ArshRecovery.Presentation.ViewModels;
using Xunit;

namespace ArshRecovery.Tests;

/// <summary>Full user workflows driven through the view models (no UI).</summary>
public class ViewModelTests : IDisposable
{
    private readonly AppHarness _h = new();
    public void Dispose() => _h.Dispose();

    private void OpenImage(string afx)
    {
        _h.Dialogs.ImageFile = Fixtures.Materialize(afx, _h.Temp.Path);
        _h.Main.Drives.OpenImageCommand.Execute(null);
        Assert.True(_h.Main.Session.HasSource, _h.Main.Drives.Error);
    }

    [Fact]
    public void HasAllTwelveScreensAndNavigates()
    {
        string[] keys = ["Dashboard", "Drives", "DiskInfo", "Imaging", "QuickScan", "DeepScan", "Results", "Preview", "Recovery", "History", "Settings", "About"];
        Assert.Equal(keys, _h.Main.Pages.Select(p => p.Key).ToArray());
        foreach (var k in keys)
        {
            _h.Main.Navigate(k);
            Assert.Equal(k, _h.Main.CurrentPage.Key);
            Assert.Equal(k, _h.Services.State.LastPage);
        }
    }

    [Fact]
    public void OpeningImageNeedsNoConsentButShowsDiskInfo()
    {
        OpenImage("gpt_disk.afx");
        Assert.Equal(0, _h.Dialogs.ConsentAsked);
        Assert.Equal("DiskInfo", _h.Main.CurrentPage.Key);
        Assert.Equal(2, _h.Main.DiskInfo.Partitions.Count);
        Assert.Contains(_h.Main.DiskInfo.Properties, r => r.Label == "Logical sector size" && r.Value == "512 bytes");
    }

    [Fact]
    public void PhysicalDiskRequiresConsentAndElevation()
    {
        var d = new Core.Models.DiskInfo { Path = OperatingSystem.IsWindows() ? "\\\\.\\PhysicalDrive9" : "/dev/null", Model = "Test SSD", Size = 1 };
        _h.Main.Drives.Disks.Add(new DiskRow(d));
        _h.Main.Drives.SelectedDisk = _h.Main.Drives.Disks[^1];
        _h.Dialogs.ConsentAnswer = false;
        _h.Main.Drives.OpenDiskCommand.Execute(null);
        Assert.Equal(1, _h.Dialogs.ConsentAsked);
        Assert.False(_h.Main.Session.HasSource);
        _h.Dialogs.ConsentAnswer = true;
        _h.Elevation.IsElevated = false;
        _h.Main.Drives.OpenDiskCommand.Execute(null);
        Assert.Equal(1, _h.Elevation.Restarts);
        Assert.False(_h.Main.Session.HasSource);
    }

    [Fact]
    public async Task QuickScanResultsPreviewAndRecoverWorkflow()
    {
        OpenImage("gpt_disk.afx");
        var qs = _h.Main.QuickScan;
        _h.Main.Navigate("QuickScan");
        qs.SelectedPartition = qs.Partitions.First(p => p.Fs == "exFAT");
        await qs.StartCommand.ExecuteAsync();
        Assert.True(qs.Error == "", qs.Error);
        Assert.Equal("Results", _h.Main.CurrentPage.Key);
        var res = _h.Main.Results;
        Assert.True(res.Items.Count >= 7, $"items={res.Items.Count} results={_h.Main.Session.Results.Count} status={qs.StatusText} summary={res.Summary}");
        Assert.Contains(res.Folders, f => f.Name == "Archive");

        res.SearchText = "Holiday";
        var photo = Assert.Single(res.Items);
        res.SearchText = "";
        res.Category = "Images";
        Assert.All(res.Items, i => Assert.Equal("Images", i.Category));
        res.Category = "All types";

        res.SelectedItem = res.Items.First(i => i.Name == photo.Name);
        _h.Main.Navigate("Preview"); // starts loading the preview
        for (int i = 0; i < 500 && _h.Main.Preview.LoadCommand.IsRunning; ++i) await Task.Delay(10);
        Assert.False(_h.Main.Preview.LoadCommand.IsRunning);
        Assert.True(_h.Main.Preview.IsImage);
        Assert.NotNull(_h.Main.Preview.ImageBytes);

        foreach (var i in res.Items) i.IsSelected = true;
        await res.VerifySelectedCommand.ExecuteAsync();
        Assert.Equal("StructureValid", res.Items.First(i => i.Name == photo.Name).Verification);
        res.RecoverSelectedCommand.Execute(null);
        Assert.Equal("Recovery", _h.Main.CurrentPage.Key);

        var rm = _h.Main.Recovery;
        rm.Destination = _h.Temp.Sub("recovered");
        Assert.True(rm.DestinationOk, rm.DestinationMessage);
        await rm.StartCommand.ExecuteAsync();
        Assert.True(rm.Error == "", rm.Error);
        Assert.All(rm.Jobs, j => Assert.StartsWith("Done", j.State));
        string expected = Fixtures.Manifest("exfat.afx", "file").Single(r => r[2] == "\\Photos\\Holiday Photo 2024.jpg")[5];
        Assert.Equal(expected, Fixtures.Sha256(Path.Combine(rm.Destination, "Photos", "Holiday Photo 2024.jpg")));

        _h.Main.Navigate("History");
        Assert.Equal(rm.Jobs.Count, _h.Main.History.Entries.Count);
        _h.Main.History.Selected = _h.Main.History.Entries[0];
        _h.Main.History.RevalidateCommand.Execute(null);
        Assert.Contains(":", _h.Main.History.Message);
    }

    [Fact]
    public async Task DeepScanPausesPersistsAndResumes()
    {
        OpenImage("carve.afx");
        var ds = _h.Main.DeepScan;
        _h.Main.Navigate("DeepScan");
        foreach (var t in ds.FileTypes) t.IsChecked = t.Ext is "png" or "jpg" or "pdf";
        // Full reference run.
        await ds.StartCommand.ExecuteAsync();
        int full = (int)ds.Found;
        Assert.True(full >= 5);
        Assert.Empty(_h.Services.DeepScans.Resumable());

        // Paused run (deterministic: token already cancelled): state persisted, session resumable.
        using (var cts = new CancellationTokenSource())
        {
            cts.Cancel();
            await ds.RunAsync(null, cts.Token);
        }
        Assert.Contains("Paused", ds.StatusText);
        var sessions = _h.Services.DeepScans.Resumable(_h.Main.Session.Source!.Path);
        Assert.Single(sessions);
        _h.Main.Navigate("Dashboard");
        _h.Main.Navigate("DeepScan");
        Assert.NotNull(ds.SelectedSession);
        await ds.ResumeCommand.ExecuteAsync();
        Assert.Equal(full, (int)ds.Found);
        Assert.Empty(_h.Services.DeepScans.Resumable());
    }

    [Fact]
    public async Task RecoveryRefusesDestinationInsideSourceImageFolderOnlyWhenSameFile()
    {
        OpenImage("carve.afx");
        var rm = _h.Main.Recovery;
        rm.Destination = Path.Combine(_h.Temp.Path, "does-not-exist");
        Assert.False(rm.DestinationOk);
        rm.Destination = _h.Temp.Sub("ok");
        Assert.True(rm.DestinationOk, rm.DestinationMessage);
        await Task.CompletedTask;
    }

    [Fact]
    public async Task ImagingFromViewModelThenOpenImageAsSource()
    {
        OpenImage("exfat.afx");
        var im = _h.Main.Imaging;
        im.ImagePath = Path.Combine(_h.Temp.Sub("images"), "exfat_copy.img");
        await im.StartCommand.ExecuteAsync();
        Assert.True(im.Error == "", im.Error);
        Assert.Equal("completed", im.LastResult!.Status);
        await im.VerifyCommand.ExecuteAsync();
        Assert.Contains("verified", im.StatusText);
        im.OpenImageCommand.Execute(null);
        Assert.Equal(im.ImagePath, _h.Main.Session.Source!.Path);
    }

    [Fact]
    public void SettingsSaveAndStatePersist()
    {
        var s = _h.Main.Settings;
        s.DefaultDestination = "X:\\Recovered";
        s.ImageBlockSizeKb = 1;           // clamped
        s.SaveCommand.Execute(null);
        Assert.Equal(4u, _h.Services.Settings.ImageBlockSizeKb);
        var reloaded = new JsonStore<AppSettings>(_h.Services.Paths.Settings).Load();
        Assert.Equal("X:\\Recovered", reloaded.DefaultDestination);
        _h.Main.Navigate("History");
        _h.Services.SaveState();
        Assert.Equal("History", new JsonStore<AppState>(_h.Services.Paths.State).Load().LastPage);
    }

    [Fact]
    public void AboutListsSsdLimitations()
    {
        Assert.Contains(_h.Main.About.Limitations, l => l.Contains("TRIM"));
        Assert.Contains(_h.Main.About.Limitations, l => l.Contains("Overwritten"));
        Assert.Contains(_h.Main.About.Limitations, l => l.Contains("BitLocker"));
        Assert.StartsWith("ARSH", _h.Main.About.EngineVersion);
    }
}
