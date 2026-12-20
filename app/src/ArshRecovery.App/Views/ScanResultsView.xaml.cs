using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using ArshRecovery.Presentation.ViewModels;

namespace ArshRecovery.App.Views;

public partial class ScanResultsView : UserControl
{
    public ScanResultsView() => InitializeComponent();

    private ScanResultsViewModel? Vm => DataContext as ScanResultsViewModel;

    private void OnFolderSelected(object sender, RoutedPropertyChangedEventArgs<object> e)
    {
        if (Vm is { } vm) vm.SelectedFolder = e.NewValue as FolderNode;
    }

    private void OnDoubleClick(object sender, MouseButtonEventArgs e)
    {
        if (Vm is { } vm && vm.PreviewCommand.CanExecute(null)) vm.PreviewCommand.Execute(null);
    }

    private void OnCheckClicked(object sender, RoutedEventArgs e) => Vm?.UpdateSummary();
}
