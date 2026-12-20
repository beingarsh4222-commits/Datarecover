using System.Windows;
using ArshRecovery.Core.Services;

namespace ArshRecovery.App;

public partial class MainWindow : Window
{
    public MainWindow() => InitializeComponent();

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
