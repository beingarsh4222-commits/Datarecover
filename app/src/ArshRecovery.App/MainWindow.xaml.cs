using System.Windows;
using System.Windows.Input;
using ArshRecovery.Presentation.ViewModels;
using ArshRecovery.Core.Services;

namespace ArshRecovery.App;

public partial class MainWindow : Window
{
    public MainWindow() => InitializeComponent();

    /// <summary>Mouse side buttons (XButton1 = back, XButton2 = forward).</summary>
    private void OnPreviewMouseDown(object sender, MouseButtonEventArgs e)
    {
        if (DataContext is not MainViewModel vm) return;
        if (e.ChangedButton == MouseButton.XButton1 && vm.BackCommand.CanExecute(null)) { vm.BackCommand.Execute(null); e.Handled = true; }
        else if (e.ChangedButton == MouseButton.XButton2 && vm.ForwardCommand.CanExecute(null)) { vm.ForwardCommand.Execute(null); e.Handled = true; }
    }

    public void RestoreState(AppState s)
    {
        if (s.WindowWidth >= MinWidth && s.WindowWidth <= SystemParameters.VirtualScreenWidth) Width = s.WindowWidth;
        if (s.WindowHeight >= MinHeight && s.WindowHeight <= SystemParameters.VirtualScreenHeight) Height = s.WindowHeight;
        if (s.WindowMaximized) WindowState = WindowState.Maximized;
    }

    public void SaveState(AppState s)
    {
        s.WindowMaximized = WindowState == WindowState.Maximized;
        var b = WindowState == WindowState.Normal ? new Rect(Left, Top, Width, Height) : RestoreBounds;
        if (b.Width > 0) { s.WindowWidth = b.Width; s.WindowHeight = b.Height; }
    }
}
