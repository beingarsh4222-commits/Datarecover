using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;

namespace ArshRecovery.Core.Data;

/// <summary>
/// Minimal SQLite binding. On Windows 10/11 it uses the system's
/// winsqlite3.dll (no redistribution needed); elsewhere libsqlite3.
/// </summary>
internal static class SqliteNative
{
    private const string Lib = "arsh_sqlite3";
    public const int SQLITE_OK = 0, SQLITE_ROW = 100, SQLITE_DONE = 101;
    public const int SQLITE_INTEGER = 1, SQLITE_FLOAT = 2, SQLITE_TEXT = 3, SQLITE_BLOB = 4, SQLITE_NULL = 5;
    public const int OPEN_READWRITE = 0x2, OPEN_CREATE = 0x4, OPEN_FULLMUTEX = 0x10000;
    public static readonly IntPtr TRANSIENT = new(-1);

    static SqliteNative()
    {
        NativeLibrary.SetDllImportResolver(typeof(SqliteNative).Assembly, Resolve);
    }

    public static void EnsureResolver() { }

    private static IntPtr Resolve(string name, Assembly asm, DllImportSearchPath? path)
    {
        if (name != Lib) return IntPtr.Zero;
        string[] candidates = OperatingSystem.IsWindows()
            ? ["winsqlite3.dll", "sqlite3.dll", "e_sqlite3.dll"]
            : OperatingSystem.IsMacOS() ? ["libsqlite3.dylib"] : ["libsqlite3.so.0", "libsqlite3.so"];
        foreach (var c in candidates)
            if (NativeLibrary.TryLoad(c, asm, DllImportSearchPath.System32 | DllImportSearchPath.SafeDirectories, out IntPtr h))
                return h;
        throw new DllNotFoundException("SQLite runtime not found (winsqlite3.dll is part of Windows 10/11).");
    }

    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int sqlite3_open_v2(byte[] filename, out IntPtr db, int flags, IntPtr vfs);
    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int sqlite3_close_v2(IntPtr db);
    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int sqlite3_prepare_v2(IntPtr db, byte[] sql, int nbyte, out IntPtr stmt, IntPtr tail);
    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int sqlite3_step(IntPtr stmt);
    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int sqlite3_finalize(IntPtr stmt);
    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int sqlite3_bind_int64(IntPtr stmt, int i, long v);
    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int sqlite3_bind_double(IntPtr stmt, int i, double v);
    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int sqlite3_bind_text(IntPtr stmt, int i, byte[] v, int n, IntPtr destructor);
    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int sqlite3_bind_null(IntPtr stmt, int i);
    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int sqlite3_column_count(IntPtr stmt);
    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int sqlite3_column_type(IntPtr stmt, int i);
    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern long sqlite3_column_int64(IntPtr stmt, int i);
    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern double sqlite3_column_double(IntPtr stmt, int i);
    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern IntPtr sqlite3_column_text(IntPtr stmt, int i);
    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int sqlite3_column_bytes(IntPtr stmt, int i);
    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern IntPtr sqlite3_column_name(IntPtr stmt, int i);
    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern IntPtr sqlite3_errmsg(IntPtr db);
    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern long sqlite3_last_insert_rowid(IntPtr db);
    [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)] public static extern int sqlite3_busy_timeout(IntPtr db, int ms);

    public static byte[] Utf8Z(string s)
    {
        var b = new byte[Encoding.UTF8.GetByteCount(s) + 1];
        Encoding.UTF8.GetBytes(s, 0, s.Length, b, 0);
        return b;
    }
}

public sealed class SqliteException(string message) : Exception(message);

/// <summary>A row returned by <see cref="SqliteDatabase.Query{T}"/>.</summary>
public sealed class SqliteRow
{
    private readonly Dictionary<string, object?> _values;
    internal SqliteRow(Dictionary<string, object?> v) { _values = v; }
    public object? this[string col] => _values.TryGetValue(col, out var v) ? v : null;
    public string Str(string c) => this[c]?.ToString() ?? "";
    public long Long(string c) => this[c] is long l ? l : this[c] is double d ? (long)d : long.TryParse(Str(c), out var x) ? x : 0;
    public ulong ULong(string c) => unchecked((ulong)Long(c));
    public bool Bool(string c) => Long(c) != 0;
}

/// <summary>Thread-safe (serialised) SQLite connection.</summary>
public sealed class SqliteDatabase : IDisposable
{
    private IntPtr _db;
    private readonly object _lock = new();

    public SqliteDatabase(string path)
    {
        SqliteNative.EnsureResolver();
        int rc = SqliteNative.sqlite3_open_v2(SqliteNative.Utf8Z(path), out _db,
            SqliteNative.OPEN_READWRITE | SqliteNative.OPEN_CREATE | SqliteNative.OPEN_FULLMUTEX, IntPtr.Zero);
        if (rc != SqliteNative.SQLITE_OK)
        {
            string msg = _db != IntPtr.Zero ? Error() : "cannot open database";
            if (_db != IntPtr.Zero) SqliteNative.sqlite3_close_v2(_db);
            _db = IntPtr.Zero;
            throw new SqliteException(msg);
        }
        SqliteNative.sqlite3_busy_timeout(_db, 5000);
        Execute("PRAGMA journal_mode=WAL");
        Execute("PRAGMA foreign_keys=ON");
    }

    private string Error() => Marshal.PtrToStringUTF8(SqliteNative.sqlite3_errmsg(_db)) ?? "sqlite error";

    private IntPtr Prepare(string sql, object?[] args)
    {
        if (_db == IntPtr.Zero) throw new ObjectDisposedException(nameof(SqliteDatabase));
        byte[] s = SqliteNative.Utf8Z(sql);
        if (SqliteNative.sqlite3_prepare_v2(_db, s, s.Length, out IntPtr st, IntPtr.Zero) != SqliteNative.SQLITE_OK)
            throw new SqliteException(Error());
        for (int i = 0; i < args.Length; ++i)
        {
            int rc = args[i] switch
            {
                null => SqliteNative.sqlite3_bind_null(st, i + 1),
                bool b => SqliteNative.sqlite3_bind_int64(st, i + 1, b ? 1 : 0),
                int n => SqliteNative.sqlite3_bind_int64(st, i + 1, n),
                long l => SqliteNative.sqlite3_bind_int64(st, i + 1, l),
                ulong u => SqliteNative.sqlite3_bind_int64(st, i + 1, unchecked((long)u)),
                uint u => SqliteNative.sqlite3_bind_int64(st, i + 1, u),
                double d => SqliteNative.sqlite3_bind_double(st, i + 1, d),
                DateTime t => BindText(st, i + 1, t.ToUniversalTime().ToString("o")),
                _ => BindText(st, i + 1, args[i]!.ToString() ?? ""),
            };
            if (rc != SqliteNative.SQLITE_OK) { SqliteNative.sqlite3_finalize(st); throw new SqliteException(Error()); }
        }
        return st;
    }

    private static int BindText(IntPtr st, int i, string v)
    {
        byte[] b = System.Text.Encoding.UTF8.GetBytes(v);
        return SqliteNative.sqlite3_bind_text(st, i, b, b.Length, SqliteNative.TRANSIENT);
    }

    /// <summary>Executes a statement; returns last insert rowid.</summary>
    public long Execute(string sql, params object?[] args)
    {
        lock (_lock)
        {
            IntPtr st = Prepare(sql, args);
            try
            {
                int rc;
                while ((rc = SqliteNative.sqlite3_step(st)) == SqliteNative.SQLITE_ROW) { }
                if (rc != SqliteNative.SQLITE_DONE) throw new SqliteException(Error());
                return SqliteNative.sqlite3_last_insert_rowid(_db);
            }
            finally { SqliteNative.sqlite3_finalize(st); }
        }
    }

    public List<T> Query<T>(string sql, Func<SqliteRow, T> map, params object?[] args)
    {
        lock (_lock)
        {
            IntPtr st = Prepare(sql, args);
            var list = new List<T>();
            try
            {
                int n = SqliteNative.sqlite3_column_count(st);
                var names = new string[n];
                for (int i = 0; i < n; ++i) names[i] = Marshal.PtrToStringUTF8(SqliteNative.sqlite3_column_name(st, i)) ?? $"c{i}";
                int rc;
                while ((rc = SqliteNative.sqlite3_step(st)) == SqliteNative.SQLITE_ROW)
                {
                    var row = new Dictionary<string, object?>(n, StringComparer.OrdinalIgnoreCase);
                    for (int i = 0; i < n; ++i)
                    {
                        row[names[i]] = SqliteNative.sqlite3_column_type(st, i) switch
                        {
                            SqliteNative.SQLITE_INTEGER => SqliteNative.sqlite3_column_int64(st, i),
                            SqliteNative.SQLITE_FLOAT => SqliteNative.sqlite3_column_double(st, i),
                            SqliteNative.SQLITE_NULL => null,
                            _ => Marshal.PtrToStringUTF8(SqliteNative.sqlite3_column_text(st, i), SqliteNative.sqlite3_column_bytes(st, i)),
                        };
                    }
                    list.Add(map(new SqliteRow(row)));
                }
                if (rc != SqliteNative.SQLITE_DONE) throw new SqliteException(Error());
            }
            finally { SqliteNative.sqlite3_finalize(st); }
            return list;
        }
    }

    public void InTransaction(Action body)
    {
        lock (_lock)
        {
            Execute("BEGIN IMMEDIATE");
            try { body(); Execute("COMMIT"); }
            catch { Execute("ROLLBACK"); throw; }
        }
    }

    public void Dispose()
    {
        lock (_lock)
        {
            if (_db != IntPtr.Zero) { SqliteNative.sqlite3_close_v2(_db); _db = IntPtr.Zero; }
        }
    }
}
