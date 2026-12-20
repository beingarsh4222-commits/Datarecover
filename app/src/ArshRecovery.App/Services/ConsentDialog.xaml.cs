using System.Windows;

namespace ArshRecovery.App.Services;

public partial class ConsentDialog : Window
{
    public ConsentDialog(string disk, bool isSystem)
    {
        InitializeComponent();
        DiskText.Text = disk;
        SystemWarning.Visibility = isSystem ? Visibility.Visible : Visibility.Collapsed;
    }

    private void OnAllow(object sender, RoutedEventArgs e)
    {
        if (Understand.IsChecked != true) return;
        DialogResult = true;
    }

    private void OnCancel(object sender, RoutedEventArgs e) => DialogResult = false;
}
