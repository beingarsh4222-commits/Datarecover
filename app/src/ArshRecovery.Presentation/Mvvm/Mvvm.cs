using System.ComponentModel;
using System.Runtime.CompilerServices;
using System.Windows.Input;

namespace ArshRecovery.Presentation.Mvvm;

public abstract class ObservableObject : INotifyPropertyChanged
{
    public event PropertyChangedEventHandler? PropertyChanged;

    protected void OnPropertyChanged([CallerMemberName] string? name = null) =>
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(name));

    protected bool SetProperty<T>(ref T field, T value, [CallerMemberName] string? name = null)
    {
        if (EqualityComparer<T>.Default.Equals(field, value)) return false;
        field = value;
        OnPropertyChanged(name);
        return true;
    }
}

public sealed class RelayCommand : ICommand
{
    private readonly Action<object?> _run;
    private readonly Func<object?, bool>? _can;

    public RelayCommand(Action run, Func<bool>? can = null) : this(_ => run(), can is null ? null : _ => can()) { }
    public RelayCommand(Action<object?> run, Func<object?, bool>? can = null) { _run = run; _can = can; }

    public event EventHandler? CanExecuteChanged;
    public bool CanExecute(object? p) => _can?.Invoke(p) ?? true;
    public void Execute(object? p) { if (CanExecute(p)) _run(p); }
    public void Raise() => CanExecuteChanged?.Invoke(this, EventArgs.Empty);
}

/// <summary>
/// Runs async work, disables itself while running and routes unexpected
/// exceptions to an error handler instead of crashing the dispatcher.
/// </summary>
public sealed class AsyncCommand : ICommand, INotifyPropertyChanged
{
    private readonly Func<CancellationToken, Task> _run;
    private readonly Func<bool>? _can;
    private readonly Action<Exception>? _onError;
    private CancellationTokenSource? _cts;
    private bool _running;

    public AsyncCommand(Func<CancellationToken, Task> run, Func<bool>? can = null, Action<Exception>? onError = null)
    {
        _run = run;
        _can = can;
        _onError = onError;
    }

    public bool IsRunning
    {
        get => _running;
        private set { _running = value; PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(IsRunning))); Raise(); }
    }

    public event EventHandler? CanExecuteChanged;
    public event PropertyChangedEventHandler? PropertyChanged;
    public bool CanExecute(object? p) => !_running && (_can?.Invoke() ?? true);
    public void Raise() => CanExecuteChanged?.Invoke(this, EventArgs.Empty);
    public void Cancel() => _cts?.Cancel();

    public async void Execute(object? p) => await ExecuteAsync();

    public async Task ExecuteAsync()
    {
        if (!CanExecute(null)) return;
        _cts = new CancellationTokenSource();
        IsRunning = true;
        try { await _run(_cts.Token); }
        catch (OperationCanceledException) { }
        catch (Exception ex) when (_onError is not null) { _onError(ex); }
        finally
        {
            IsRunning = false;
            _cts.Dispose();
            _cts = null;
        }
    }
}

/// <summary>Tracks rate and ETA for progress displays.</summary>
public sealed class RateMeter
{
    private readonly System.Diagnostics.Stopwatch _sw = System.Diagnostics.Stopwatch.StartNew();
    private readonly ulong _startDone;
    public RateMeter(ulong startDone = 0) { _startDone = startDone; }

    public (string Speed, string Eta) Describe(ulong done, ulong total)
    {
        double secs = _sw.Elapsed.TotalSeconds;
        if (secs < 0.5 || done <= _startDone) return ("", "");
        double rate = (done - _startDone) / secs;
        string speed = Core.Formatting.Bytes((ulong)rate) + "/s";
        string eta = total > done && rate > 0 ? Core.Formatting.Duration(TimeSpan.FromSeconds((total - done) / rate)) : "";
        return (speed, eta);
    }
}
