using System.Globalization;
using System.IO;
using System.Windows;
using System.Windows.Data;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace ArshRecovery.App.Converters;

public sealed class BoolToVisibilityConverter : IValueConverter
{
    public bool Invert { get; set; }
    public object Convert(object value, Type t, object p, CultureInfo c) =>
        (value is true) ^ Invert ? Visibility.Visible : Visibility.Collapsed;
    public object ConvertBack(object value, Type t, object p, CultureInfo c) => ((value is Visibility v && v == Visibility.Visible) ^ Invert);
}

public sealed class NullToVisibilityConverter : IValueConverter
{
    public object Convert(object? value, Type t, object p, CultureInfo c) =>
        value is null || (value is string s && s.Length == 0) ? Visibility.Collapsed : Visibility.Visible;
    public object ConvertBack(object value, Type t, object p, CultureInfo c) => Binding.DoNothing;
}

public sealed class InverseBoolConverter : IValueConverter
{
    public object Convert(object value, Type t, object p, CultureInfo c) => value is not true;
    public object ConvertBack(object value, Type t, object p, CultureInfo c) => value is not true;
}

public sealed class PercentConverter : IValueConverter
{
    public object Convert(object value, Type t, object p, CultureInfo c) => value is double d ? $"{d * 100:0.0} %" : "";
    public object ConvertBack(object value, Type t, object p, CultureInfo c) => Binding.DoNothing;
}

public sealed class VerificationToBrushConverter : IValueConverter
{
    private static readonly Brush Green = Freeze(Color.FromRgb(0x22, 0xC5, 0x5E));
    private static readonly Brush Yellow = Freeze(Color.FromRgb(0xEA, 0xB3, 0x08));
    private static readonly Brush Red = Freeze(Color.FromRgb(0xEF, 0x44, 0x44));
    private static readonly Brush Grey = Freeze(Color.FromRgb(0x8A, 0x94, 0xA8));
    private static Brush Freeze(Color c) { var b = new SolidColorBrush(c); b.Freeze(); return b; }

    public object Convert(object value, Type t, object p, CultureInfo c) => (value as string) switch
    {
        "StructureValid" => Green,
        "HeaderValid" or "NoValidator" => Yellow,
        "Truncated" => Yellow,
        "Zeroed" or "Mismatch" or "Unreadable" or "Unsupported" or "Corrupted" => Red,
        _ => Grey,
    };
    public object ConvertBack(object value, Type t, object p, CultureInfo c) => Binding.DoNothing;
}

/// <summary>Colour of an engine recovery status (VERIFIED, PARTIALLY_RECOVERABLE, ...).</summary>
public sealed class RecoveryStatusToBrushConverter : IValueConverter
{
    private static readonly Brush Green = Freeze(Color.FromRgb(0x22, 0xC5, 0x5E));
    private static readonly Brush Yellow = Freeze(Color.FromRgb(0xEA, 0xB3, 0x08));
    private static readonly Brush Orange = Freeze(Color.FromRgb(0xF9, 0x73, 0x16));
    private static readonly Brush Red = Freeze(Color.FromRgb(0xEF, 0x44, 0x44));
    private static readonly Brush Grey = Freeze(Color.FromRgb(0x8A, 0x94, 0xA8));
    private static Brush Freeze(Color c) { var b = new SolidColorBrush(c); b.Freeze(); return b; }

    public object Convert(object value, Type t, object p, CultureInfo c) => (value as string) switch
    {
        "VERIFIED" => Green,
        "PARTIALLY_RECOVERABLE" => Yellow,
        "CORRUPTED" => Orange,
        "ZERO_FILLED" or "METADATA_ONLY" or "UNRECOVERABLE" => Red,
        _ => Grey,
    };
    public object ConvertBack(object value, Type t, object p, CultureInfo c) => Binding.DoNothing;
}

public sealed class ConfidenceToBrushConverter : IValueConverter
{
    public object Convert(object value, Type t, object p, CultureInfo c)
    {
        int v = value is int i ? i : 0;
        var color = v >= 80 ? Color.FromRgb(0x22, 0xC5, 0x5E) : v >= 50 ? Color.FromRgb(0xEA, 0xB3, 0x08) : Color.FromRgb(0xEF, 0x44, 0x44);
        var b = new SolidColorBrush(color);
        b.Freeze();
        return b;
    }
    public object ConvertBack(object value, Type t, object p, CultureInfo c) => Binding.DoNothing;
}

/// <summary>
/// Decodes untrusted image bytes in memory. Decoding is size-limited and any
/// decoder failure simply yields no preview; the data is never written to disk
/// or passed to another application for display.
/// </summary>
public sealed class BytesToImageConverter : IValueConverter
{
    public object? Convert(object? value, Type t, object p, CultureInfo c)
    {
        if (value is not byte[] bytes || bytes.Length == 0) return null;
        try
        {
            var img = new BitmapImage();
            using var ms = new MemoryStream(bytes, writable: false);
            img.BeginInit();
            img.CacheOption = BitmapCacheOption.OnLoad;
            img.CreateOptions = BitmapCreateOptions.IgnoreColorProfile | BitmapCreateOptions.PreservePixelFormat;
            img.DecodePixelWidth = 1600;
            img.StreamSource = ms;
            img.EndInit();
            img.Freeze();
            return img;
        }
        catch (Exception ex) when (ex is NotSupportedException or FileFormatException or InvalidOperationException or ArgumentException or OverflowException or IOException)
        {
            return null;
        }
    }
    public object ConvertBack(object value, Type t, object p, CultureInfo c) => Binding.DoNothing;
}
