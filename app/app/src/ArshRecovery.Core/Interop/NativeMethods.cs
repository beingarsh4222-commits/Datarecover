using System.Runtime.InteropServices;

namespace ArshRecovery.Core.Interop;

/// <summary>P/Invoke declarations for ArshEngine.dll (see engine/include/arsh/arsh_engine.h).</summary>
internal static class NativeMethods
{
    private const string Lib = "ArshEngine";

    public const int ARSH_OK = 0;
    public const int ARSH_E_INVALID_ARG = -1;
    public const int ARSH_E_IO = -2;
    public const int ARSH_E_DEVICE_REMOVED = -3;
    public const int ARSH_E_PARSE = -4;
    public const int ARSH_E_CANCELLED = -5;
    public const int ARSH_E_ACCESS_DENIED = -6;
    public const int ARSH_E_SAME_DISK = -7;
    public const int ARSH_E_CONSENT_REQUIRED = -8;
    public const int ARSH_E_EXISTS = -9;

    public const uint ARSH_OPEN_CONSENT_GIVEN = 0x1;
    public const uint ARSH_SCAN_DELETED_ONLY = 0x1;
    public const uint ARSH_SCAN_QUICK_VERIFY = 0x2;

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    public delegate int ProgressCallback(IntPtr user, ulong done, ulong total);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    public delegate void ItemCallback(IntPtr user, IntPtr json);

    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
    public static extern IntPtr arsh_version();

    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
    public static extern void arsh_free(IntPtr p);

    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
    public static extern int arsh_list_disks(out IntPtr json);

    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
    public static extern int arsh_open([MarshalAs(UnmanagedType.LPUTF8Str)] string path, uint flags, out SourceSafeHandle source, out IntPtr errJson);

    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
    public static extern void arsh_close(IntPtr source);

    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
    public static extern int arsh_source_info(SourceSafeHandle source, out IntPtr json);

    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
    public static extern int arsh_find_partitions(SourceSafeHandle source, ulong start, ulong end, ProgressCallback? progress,
        IntPtr user, out IntPtr json);

    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
    public static extern int arsh_read(SourceSafeHandle source, ulong offset, [Out] byte[] buffer, uint len, out uint read);

    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
    public static extern int arsh_fs_scan(SourceSafeHandle source, ulong volumeOffset, ulong volumeLength, uint flags,
        ProgressCallback? progress, ItemCallback? onItem, IntPtr user, out ScanSafeHandle scan, out IntPtr summaryJson);

    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
    public static extern void arsh_scan_free(IntPtr scan);

    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
    public static extern int arsh_fs_verify(ScanSafeHandle scan, ulong index, int deep, out IntPtr json);

    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
    public static extern int arsh_fs_read(ScanSafeHandle scan, ulong index, ulong offset, [Out] byte[] buffer, uint len, out uint read);

    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
    public static extern int arsh_fs_recover(ScanSafeHandle scan, ulong index, [MarshalAs(UnmanagedType.LPUTF8Str)] string destDir,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? fileName, ProgressCallback? progress, IntPtr user, out IntPtr json);

    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
    public static extern int arsh_carve(SourceSafeHandle source, [MarshalAs(UnmanagedType.LPUTF8Str)] string optionsJson,
        ProgressCallback? progress, ItemCallback? onItem, IntPtr user, out IntPtr summaryJson);

    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
    public static extern int arsh_carve_recover(SourceSafeHandle source, ulong offset, ulong length,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string typeExt, [MarshalAs(UnmanagedType.LPUTF8Str)] string destDir,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string fileName, ProgressCallback? progress, IntPtr user, out IntPtr json);

    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
    public static extern int arsh_check_destination(SourceSafeHandle source, [MarshalAs(UnmanagedType.LPUTF8Str)] string destDir, out IntPtr json);

    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
    public static extern int arsh_image_create(SourceSafeHandle source, [MarshalAs(UnmanagedType.LPUTF8Str)] string imagePath,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string optionsJson, ProgressCallback? progress, IntPtr user, out IntPtr json);

    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
    public static extern int arsh_image_verify([MarshalAs(UnmanagedType.LPUTF8Str)] string imagePath, ProgressCallback? progress,
        IntPtr user, out IntPtr json);

    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
    public static extern int arsh_validate_file([MarshalAs(UnmanagedType.LPUTF8Str)] string path, out IntPtr json);

    /// <summary>Copies and frees an engine-allocated UTF-8 string.</summary>
    public static string TakeString(IntPtr p)
    {
        if (p == IntPtr.Zero) return string.Empty;
        try { return Marshal.PtrToStringUTF8(p) ?? string.Empty; }
        finally { arsh_free(p); }
    }
}

internal sealed class SourceSafeHandle : SafeHandle
{
    public SourceSafeHandle() : base(IntPtr.Zero, ownsHandle: true) { }
    public override bool IsInvalid => handle == IntPtr.Zero;
    protected override bool ReleaseHandle() { NativeMethods.arsh_close(handle); return true; }
}

internal sealed class ScanSafeHandle : SafeHandle
{
    public ScanSafeHandle() : base(IntPtr.Zero, ownsHandle: true) { }
    public override bool IsInvalid => handle == IntPtr.Zero;
    protected override bool ReleaseHandle() { NativeMethods.arsh_scan_free(handle); return true; }
}
