using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;
using System.Windows.Media;
using ArshRecovery.Presentation.ViewModels;

namespace ArshRecovery.App.Views;

public partial class ScanResultsView : UserControl
{
    public ScanResultsView() => InitializeComponent();

    private ScanResultsViewModel? Vm => DataContext as ScanResultsViewModel;

    private void OnFolderSelected(object sender, RoutedPropertyChangedEventArgs<object> e)
    {
        if (Vm is { } vm && e.NewValue is FolderNode node) vm.SelectedFolder = node;
    }

    /// <summary>Clicking anywhere on a row (except the checkbox itself) ticks / unticks that file.</summary>
    private void OnRowClicked(object sender, MouseButtonEventArgs e)
    {
        if (e.ChangedButton != MouseButton.Left || e.ClickCount > 1) return;
        if (FindAncestor<ToggleButton>(e.OriginalSource as DependencyObject) is not null) return; // checkbox handles itself
        if (sender is DataGridRow { Item: ResultItem item }) item.Toggle();
    }

    private void OnDoubleClick(object sender, MouseButtonEventArgs e)
    {
        if (FindAncestor<DataGridRow>(e.OriginalSource as DependencyObject) is null) return; // ignore header / scrollbar clicks
        if (Vm is { } vm && vm.PreviewCommand.CanExecute(null)) vm.PreviewCommand.Execute(null);
    }

    /// <summary>Keyboard: Space ticks the highlighted file, Enter opens the preview.</summary>
    private void OnGridKeyDown(object sender, KeyEventArgs e)
    {
        if (Vm is not { } vm) return;
        if (e.Key == Key.Space && vm.SelectedItem is { } item)
        {
            item.Toggle();
            e.Handled = true;
        }
        else if (e.Key == Key.Enter && vm.PreviewCommand.CanExecute(null))
        {
            vm.PreviewCommand.Execute(null);
            e.Handled = true;
        }
    }

    private static T? FindAncestor<T>(DependencyObject? d) where T : DependencyObject
    {
        while (d is not null)
        {
            if (d is T t) return t;
            d = d is Visual or System.Windows.Media.Media3D.Visual3D ? VisualTreeHelper.GetParent(d) : LogicalTreeHelper.GetParent(d);
        }
        return null;
    }
}
