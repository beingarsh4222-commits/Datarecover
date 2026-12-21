using ArshRecovery.Core.Models;
using ArshRecovery.Presentation.ViewModels;
using Xunit;

namespace ArshRecovery.Tests;

/// <summary>Back/Forward history and result-selection behaviour (UI bug-fix round 1).</summary>
public class NavigationSelectionTests : IDisposable
{
    private readonly AppHarness _h = new();
    public void Dispose() => _h.Dispose();

    private static ResultItem Fs(int i, string path, string verification, ulong size = 1000, bool deleted = true) =>
        new(new FsItem
        {
            Index = (ulong)i, Name = System.IO.Path.GetFileName(path.Replace('\\', '/')), Path = path, Size = size,
            Deleted = deleted, Verification = verification, Type = System.IO.Path.GetExtension(path).TrimStart('.'),
        });

    private ScanResultsViewModel LoadResults(params ResultItem[] items)
    {
        foreach (var i in items) _h.Main.Session.Results.Add(i);
        _h.Main.Navigate("Results");
        return _h.Main.Results;
    }

    // ---------------------------------------------------------------- navigation

    [Fact]
    public void BackAndForwardFollowHistory()
    {
        var m = _h.Main;
        m.Navigate("Dashboard");
        Assert.False(m.BackCommand.CanExecute(null) && m.BackHistory.Count == 0);
        string[] path = ["Drives", "DiskInfo", "QuickScan", "Results", "Preview", "Recovery", "History", "Settings"];
        foreach (var k in path) m.Navigate(k);
        Assert.Equal("Settings", m.CurrentPage.Key);
        Assert.False(m.CanGoForward);
        Assert.False(m.ForwardCommand.CanExecute(null));

        m.BackCommand.Execute(null);
        Assert.Equal("History", m.CurrentPage.Key);
        m.BackCommand.Execute(null);
        Assert.Equal("Recovery", m.CurrentPage.Key);
        Assert.True(m.CanGoForward);
        m.ForwardCommand.Execute(null);
        Assert.Equal("History", m.CurrentPage.Key);
        m.ForwardCommand.Execute(null);
        Assert.Equal("Settings", m.CurrentPage.Key);
        Assert.False(m.CanGoForward);

        // Walk all the way back to the start.
        int guard = 0;
        while (m.CanGoBack && guard++ < 50) m.GoBack();
        Assert.False(m.CanGoBack);
        Assert.False(m.BackCommand.CanExecute(null));
        Assert.Contains("Back", m.BackToolTip);
    }

    [Fact]
    public void NewNavigationClearsForwardAndNoDuplicates()
    {
        var m = _h.Main;
        m.Navigate("Drives");
        m.Navigate("Settings");
        m.GoBack();
        Assert.True(m.CanGoForward);
        m.Navigate("About");                 // branching clears forward history
        Assert.False(m.CanGoForward);
        int before = m.BackHistory.Count;
        m.Navigate("About");                 // same page again: no duplicate entry
        m.CurrentPage = m.CurrentPage;
        Assert.Equal(before, m.BackHistory.Count);
    }

    [Fact]
    public void ReturningToResultsKeepsFiltersSearchFolderAndTicks()
    {
        var r = LoadResults(
            Fs(1, "\\Photos\\a.jpg", "StructureValid"), Fs(2, "\\Photos\\b.jpg", "HeaderValid"),
            Fs(3, "\\Docs\\c.pdf", "StructureValid"), Fs(4, "\\Docs\\d.pdf", "Zeroed"));
        r.BuildFolders();
        r.SelectedFolder = r.Folders.Single(f => f.Name == "Photos");
        r.SearchText = "a";
        r.Items[0].IsSelected = true;
        Assert.Single(r.Items);

        _h.Main.Navigate("Settings");
        _h.Main.GoBack();

        Assert.Equal("Results", _h.Main.CurrentPage.Key);
        Assert.Equal("a", r.SearchText);
        Assert.Equal("\\Photos", r.SelectedFolder!.FullPath);
        Assert.Single(r.Items);
        Assert.True(r.Items[0].IsSelected);
        Assert.Equal(1, r.SelectedCount);
        Assert.Equal(4, _h.Main.Session.Results.Count); // results not cleared
    }

    [Fact]
    public void NavigatingDoesNotTouchSavedDeepScanSessions()
    {
        var s = _h.Services.DeepScans.Create("disk.img", 0, 1 << 20, "jpg", false);
        _h.Services.DeepScans.Checkpoint(s.Id, 4096, "paused");
        foreach (var k in new[] { "DeepScan", "Results", "Dashboard", "DeepScan" }) _h.Main.Navigate(k);
        _h.Main.GoBack(); _h.Main.GoForward();
        var saved = Assert.Single(_h.Services.DeepScans.Resumable());
        Assert.Equal(4096UL, saved.NextOffset);
        Assert.Equal("paused", saved.Status);
    }

    [Fact]
    public async Task NavigationDuringQuickScanDoesNotInterruptIt()
    {
        _h.Dialogs.ImageFile = Fixtures.Materialize("ntfs.afx", _h.Temp.Path);
        _h.Main.Drives.OpenImageCommand.Execute(null);
        _h.Main.Navigate("QuickScan");
        var scan = _h.Main.QuickScan.StartCommand.ExecuteAsync();
        _h.Main.Navigate("Settings");   // user moves away while scanning
        _h.Main.GoBack();
        _h.Main.Navigate("About");
        await scan;
        Assert.Equal("", _h.Main.QuickScan.Error);
        Assert.True(_h.Main.Session.Results.Count >= 7);
        Assert.Equal("About", _h.Main.CurrentPage.Key); // not yanked to Results after leaving
    }

    // ---------------------------------------------------------------- selection

    [Fact]
    public void CheckboxSelectsAndDeselectsWithLiveCountAndSize()
    {
        var r = LoadResults(Fs(1, "\\a.jpg", "StructureValid", 1000), Fs(2, "\\b.pdf", "HeaderValid", 3000));
        Assert.Equal(0, r.SelectedCount);
        r.Items[0].IsSelected = true;
        Assert.Equal(1, r.SelectedCount);
        Assert.Equal(1000UL, r.SelectedBytes);
        Assert.Contains("1 selected", r.Summary);
        r.Items[1].Toggle();                      // row click / Space
        Assert.Equal(2, r.SelectedCount);
        Assert.Equal(4000UL, r.SelectedBytes);
        r.Items[0].Toggle();
        Assert.Equal(1, r.SelectedCount);
        Assert.Equal(3000UL, r.SelectedBytes);
        r.ToggleItemCommand.Execute(r.Items[1]);
        Assert.Equal(0, r.SelectedCount);
        Assert.Contains("0 selected (0 B)", r.Summary);
    }

    [Fact]
    public void UnrecoverableFilesCannotBeSelected()
    {
        var r = LoadResults(Fs(1, "\\z.pdf", "Zeroed"), Fs(2, "\\m.pdf", "Mismatch"), Fs(3, "\\u.pdf", "Unsupported"));
        foreach (var i in r.Items) { i.IsSelected = true; i.Toggle(); }
        Assert.Equal(0, r.SelectedCount);
        Assert.All(r.Items, i => Assert.False(i.IsSelected));
        Assert.Contains("Not recoverable", r.Items[0].SelectionHint);
    }

    [Fact]
    public void SelectAllRecoverableAndSelectNone()
    {
        var r = LoadResults(
            Fs(1, "\\ok1.jpg", "StructureValid", 10), Fs(2, "\\ok2.pdf", "Truncated", 20),
            Fs(3, "\\trim.pdf", "Zeroed", 40), Fs(4, "\\over.docx", "Mismatch", 80), Fs(5, "\\txt.txt", "NoValidator", 160));
        r.SelectAllRecoverable();
        Assert.Equal(3, r.SelectedCount);
        Assert.Equal(190UL, r.SelectedBytes);
        Assert.False(r.Items.Single(i => i.Name == "trim.pdf").IsSelected);
        Assert.False(r.Items.Single(i => i.Name == "over.docx").IsSelected);
        r.SelectNone();
        Assert.Equal(0, r.SelectedCount);
        Assert.Equal(0UL, r.SelectedBytes);
    }

    [Fact]
    public void SelectAllOnlyAffectsTheFilteredListAndFiltersKeepTicks()
    {
        var r = LoadResults(Fs(1, "\\P\\a.jpg", "StructureValid"), Fs(2, "\\P\\b.jpg", "StructureValid"), Fs(3, "\\D\\c.pdf", "StructureValid"));
        r.Category = "Images";
        r.SelectAllRecoverable();
        Assert.Equal(2, r.SelectedCount);
        Assert.False(_h.Main.Session.Results.Single(i => i.Name == "c.pdf").IsSelected);

        r.Category = "Documents";                // ticked images are now hidden, not lost
        Assert.Equal(2, r.SelectedCount);
        Assert.Equal(2, r.HiddenSelectedCount);
        Assert.Contains("2 hidden by filters", r.Summary);
        r.Category = "All types";
        Assert.Equal(0, r.HiddenSelectedCount);
        Assert.Equal(2, r.Items.Count(i => i.IsSelected));

        r.SearchText = "zzz";                    // search hides everything; ticks stay
        Assert.Empty(r.Items);
        Assert.Equal(2, r.SelectedCount);
        r.SearchText = "";
        r.SelectNone();                          // Select None clears hidden ticks too
        Assert.Equal(0, r.SelectedCount);
    }

    [Fact]
    public void FailedDeepVerificationUnticksTheFile()
    {
        var r = LoadResults(Fs(1, "\\a.jpg", "HeaderValid", 500));
        r.Items[0].IsSelected = true;
        Assert.Equal(1, r.SelectedCount);
        r.Items[0].Verification = "Zeroed";      // deep verify found TRIM zeros
        Assert.False(r.Items[0].IsSelected);
        Assert.Equal(0, r.SelectedCount);
        Assert.Equal(0UL, r.SelectedBytes);
    }

    [Fact]
    public void SelectionScalesToLargeResultLists()
    {
        var items = Enumerable.Range(0, 60000)
            .Select(i => Fs(i, $"\\Folder{i % 50}\\file{i}.jpg", i % 3 == 0 ? "Zeroed" : "StructureValid", 100)).ToArray();
        var sw = System.Diagnostics.Stopwatch.StartNew();
        var r = LoadResults(items);
        r.SelectAllRecoverable();
        Assert.Equal(40000, r.SelectedCount);
        Assert.Equal(4_000_000UL, r.SelectedBytes);
        r.Items[1].Toggle();
        Assert.Equal(39999, r.SelectedCount);
        r.SelectNone();
        Assert.Equal(0, r.SelectedCount);
        Assert.True(sw.Elapsed.TotalSeconds < 10, $"took {sw.Elapsed}");
    }

    [Fact]
    public void RemovedOrClearedResultsUpdateCounts()
    {
        var a = Fs(1, "\\a.jpg", "StructureValid", 100);
        var b = Fs(2, "\\b.jpg", "StructureValid", 200);
        var r = LoadResults(a, b);
        a.IsSelected = true; b.IsSelected = true;
        _h.Main.Session.Results.Remove(a);
        Assert.Equal(1, r.SelectedCount);
        Assert.Equal(200UL, r.SelectedBytes);
        _h.Main.Session.Results.Clear();
        Assert.Equal(0, r.SelectedCount);
        b.IsSelected = false;                    // detached items no longer affect counts
        Assert.Equal(0, r.SelectedCount);
    }

    [Fact]
    public void RecoverSelectedQueuesOnlyTickedFiles()
    {
        var r = LoadResults(Fs(1, "\\a.jpg", "StructureValid"), Fs(2, "\\b.jpg", "StructureValid"), Fs(3, "\\c.jpg", "StructureValid"));
        r.Items[0].IsSelected = true;
        r.Items[2].IsSelected = true;
        r.RecoverSelectedCommand.Execute(null);
        Assert.Equal("Recovery", _h.Main.CurrentPage.Key);
        Assert.Equal(2, _h.Main.Recovery.Jobs.Count);
    }
}
