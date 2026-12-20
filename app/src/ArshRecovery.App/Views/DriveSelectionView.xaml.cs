using System.Windows.Controls;
using System.Windows.Input;
using ArshRecovery.Presentation.ViewModels;

namespace ArshRecovery.App.Views;

public partial class DriveSelectionView : UserControl
{
    public DriveSelectionView() => InitializeComponent();

    private void OnDoubleClick(object sender, MouseButtonEventArgs e)
    {
        if (DataContext is DriveSelectionViewModel vm && vm.OpenDiskCommand.CanExecute(null)) vm.OpenDiskCommand.Execute(null);
    }
}
