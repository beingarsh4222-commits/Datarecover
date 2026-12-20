using System.Text.Json;

namespace ArshRecovery.Core.Interop;

public class EngineException : Exception
{
    public int Code { get; }
    public EngineException(int code, string message) : base(message) { Code = code; }

    internal static EngineException FromCode(int code, string json)
    {
        string msg = TryMessage(json) ?? $"engine error {code}";
        return code switch
        {
            NativeMethods.ARSH_E_DEVICE_REMOVED => new DeviceRemovedException(msg),
            NativeMethods.ARSH_E_CONSENT_REQUIRED => new ConsentRequiredException(msg),
            NativeMethods.ARSH_E_SAME_DISK => new SameDiskDestinationException(msg),
            NativeMethods.ARSH_E_ACCESS_DENIED => new AccessDeniedException(msg),
            NativeMethods.ARSH_E_CANCELLED => new EngineCancelledException(msg),
            _ => new EngineException(code, msg),
        };
    }

    internal static string? TryMessage(string json)
    {
        if (string.IsNullOrWhiteSpace(json)) return null;
        try
        {
            using var doc = JsonDocument.Parse(json);
            if (doc.RootElement.ValueKind == JsonValueKind.Object && doc.RootElement.TryGetProperty("error", out var e))
                return e.GetString();
        }
        catch (JsonException) { }
        return null;
    }
}

/// <summary>The source disk was unplugged or stopped responding.</summary>
public sealed class DeviceRemovedException(string m) : EngineException(NativeMethods.ARSH_E_DEVICE_REMOVED, m);
/// <summary>Raw disk access attempted without the user's explicit consent.</summary>
public sealed class ConsentRequiredException(string m) : EngineException(NativeMethods.ARSH_E_CONSENT_REQUIRED, m);
/// <summary>Recovery destination is on the source disk.</summary>
public sealed class SameDiskDestinationException(string m) : EngineException(NativeMethods.ARSH_E_SAME_DISK, m);
/// <summary>Administrator rights are needed for raw disk access.</summary>
public sealed class AccessDeniedException(string m) : EngineException(NativeMethods.ARSH_E_ACCESS_DENIED, m);
public sealed class EngineCancelledException(string m) : EngineException(NativeMethods.ARSH_E_CANCELLED, m);
