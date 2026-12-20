using System.Globalization;
using System.Text;
using ArshRecovery.Core.Models;

namespace ArshRecovery.Core.Data;

public sealed class HistoryEntry
{
    public long Id { get; set; }
    public DateTime TimestampUtc { get; set; }
    public string SourcePath { get; set; } = "";
    public string ItemName { get; set; } = "";
    public string ItemPath { get; set; } = "";
    public string Origin { get; set; } = "";       // "filesystem" or "carved"
    public string OutputPath { get; set; } = "";
    public ulong Size { get; set; }
    public string Sha256 { get; set; } = "";
    public string Verification { get; set; } = "";
    public bool Success { get; set; }
    public string Error { get; set; } = "";
    public string Note { get; set; } = "";
}

public sealed class DeepScanSession
{
    public long Id { get; set; }
    public string SourcePath { get; set; } = "";
    public ulong RangeStart { get; set; }
    public ulong RangeEnd { get; set; }
    public string Types { get; set; } = "";
    public bool IncludeText { get; set; }
    public ulong NextOffset { get; set; }
    public string Status { get; set; } = "running"; // running, paused, completed, interrupted
    public DateTime StartedUtc { get; set; }
    public DateTime UpdatedUtc { get; set; }
    public long Found { get; set; }
}

/// <summary>Owns the application database and its schema.</summary>
public sealed class AppDatabase : IDisposable
{
    public SqliteDatabase Db { get; }
    public const int SchemaVersion = 1;

    public AppDatabase(string path)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(Path.GetFullPath(path))!);
        Db = new SqliteDatabase(path);
        Db.Execute("""
            CREATE TABLE IF NOT EXISTS recovery_history(
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                ts TEXT NOT NULL, source_path TEXT, item_name TEXT, item_path TEXT, origin TEXT,
                output_path TEXT, size INTEGER, sha256 TEXT, verification TEXT, success INTEGER,
                error TEXT, note TEXT)
            """);
        Db.Execute("""
            CREATE TABLE IF NOT EXISTS deep_scan_sessions(
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                source_path TEXT NOT NULL, range_start INTEGER, range_end INTEGER, types TEXT, include_text INTEGER,
                next_offset INTEGER, status TEXT, started TEXT, updated TEXT, found INTEGER DEFAULT 0)
            """);
        Db.Execute("""
            CREATE TABLE IF NOT EXISTS carved_items(
                session_id INTEGER NOT NULL REFERENCES deep_scan_sessions(id) ON DELETE CASCADE,
                offset INTEGER NOT NULL, length INTEGER, type TEXT, label TEXT, verification TEXT, confidence INTEGER,
                fragmented INTEGER, size_estimated INTEGER, note TEXT, sha256 TEXT, duplicate_of INTEGER,
                PRIMARY KEY(session_id, offset))
            """);
        Db.Execute("CREATE TABLE IF NOT EXISTS meta(key TEXT PRIMARY KEY, value TEXT)");
        Db.Execute("INSERT OR IGNORE INTO meta(key, value) VALUES('schema', ?)", SchemaVersion.ToString(CultureInfo.InvariantCulture));
    }

    public void Dispose() => Db.Dispose();
}

public sealed class HistoryRepository(AppDatabase app)
{
    private readonly SqliteDatabase _db = app.Db;

    public long Add(HistoryEntry e)
    {
        e.Id = _db.Execute("""
            INSERT INTO recovery_history(ts, source_path, item_name, item_path, origin, output_path, size, sha256,
                verification, success, error, note) VALUES(?,?,?,?,?,?,?,?,?,?,?,?)
            """, e.TimestampUtc, e.SourcePath, e.ItemName, e.ItemPath, e.Origin, e.OutputPath, e.Size, e.Sha256,
            e.Verification, e.Success, e.Error, e.Note);
        return e.Id;
    }

    public List<HistoryEntry> List(int limit = 5000, string? search = null)
    {
        string where = string.IsNullOrWhiteSpace(search) ? "" : "WHERE item_name LIKE ? OR item_path LIKE ? OR output_path LIKE ?";
        object?[] args = string.IsNullOrWhiteSpace(search)
            ? [limit]
            : [$"%{search}%", $"%{search}%", $"%{search}%", limit];
        return _db.Query($"SELECT * FROM recovery_history {where} ORDER BY id DESC LIMIT ?", Map, args);
    }

    public void Clear() => _db.Execute("DELETE FROM recovery_history");

    private static HistoryEntry Map(SqliteRow r) => new()
    {
        Id = r.Long("id"),
        TimestampUtc = DateTime.TryParse(r.Str("ts"), CultureInfo.InvariantCulture, DateTimeStyles.RoundtripKind, out var t) ? t : DateTime.MinValue,
        SourcePath = r.Str("source_path"),
        ItemName = r.Str("item_name"),
        ItemPath = r.Str("item_path"),
        Origin = r.Str("origin"),
        OutputPath = r.Str("output_path"),
        Size = r.ULong("size"),
        Sha256 = r.Str("sha256"),
        Verification = r.Str("verification"),
        Success = r.Bool("success"),
        Error = r.Str("error"),
        Note = r.Str("note"),
    };

    public static string ToCsv(IEnumerable<HistoryEntry> rows)
    {
        static string Q(string s) => "\"" + s.Replace("\"", "\"\"") + "\"";
        var sb = new StringBuilder("timestamp_utc,success,item_name,item_path,origin,output_path,size,sha256,verification,error,note,source\r\n");
        foreach (var e in rows)
            sb.Append(string.Join(",", Q(e.TimestampUtc.ToString("o", CultureInfo.InvariantCulture)), e.Success ? "1" : "0", Q(e.ItemName),
                Q(e.ItemPath), Q(e.Origin), Q(e.OutputPath), e.Size.ToString(CultureInfo.InvariantCulture), Q(e.Sha256), Q(e.Verification),
                Q(e.Error), Q(e.Note), Q(e.SourcePath))).Append("\r\n");
        return sb.ToString();
    }
}

public sealed class DeepScanRepository(AppDatabase app)
{
    private readonly SqliteDatabase _db = app.Db;

    public DeepScanSession Create(string source, ulong start, ulong end, string types, bool text)
    {
        var s = new DeepScanSession
        {
            SourcePath = source, RangeStart = start, RangeEnd = end, Types = types, IncludeText = text,
            NextOffset = start, Status = "running", StartedUtc = DateTime.UtcNow, UpdatedUtc = DateTime.UtcNow,
        };
        s.Id = _db.Execute("""
            INSERT INTO deep_scan_sessions(source_path, range_start, range_end, types, include_text, next_offset, status, started, updated)
            VALUES(?,?,?,?,?,?,?,?,?)
            """, s.SourcePath, s.RangeStart, s.RangeEnd, s.Types, s.IncludeText, s.NextOffset, s.Status, s.StartedUtc, s.UpdatedUtc);
        return s;
    }

    public void Checkpoint(long id, ulong nextOffset, string status)
    {
        _db.Execute("UPDATE deep_scan_sessions SET next_offset=?, status=?, updated=?, found=(SELECT COUNT(*) FROM carved_items WHERE session_id=?) WHERE id=?",
            nextOffset, status, DateTime.UtcNow, id, id);
    }

    public void AddItem(long sessionId, CarvedItem c)
    {
        _db.Execute("""
            INSERT OR REPLACE INTO carved_items(session_id, offset, length, type, label, verification, confidence, fragmented,
                size_estimated, note, sha256, duplicate_of) VALUES(?,?,?,?,?,?,?,?,?,?,?,?)
            """, sessionId, c.Offset, c.Length, c.Type, c.Label, c.Verification, c.Confidence, c.Fragmented, c.SizeEstimated,
            c.Note, c.Sha256, c.DuplicateOf);
    }

    public List<CarvedItem> Items(long sessionId) =>
        _db.Query("SELECT rowid, * FROM carved_items WHERE session_id=? ORDER BY offset", r => new CarvedItem
        {
            Id = r.ULong("rowid"), Offset = r.ULong("offset"), Length = r.ULong("length"), Type = r.Str("type"),
            Label = r.Str("label"), Verification = r.Str("verification"), Confidence = (int)r.Long("confidence"),
            Fragmented = r.Bool("fragmented"), SizeEstimated = r.Bool("size_estimated"), Note = r.Str("note"),
            Sha256 = r.Str("sha256"), DuplicateOf = r.Long("duplicate_of"),
        }, sessionId);

    /// <summary>Sessions that can be resumed (paused or interrupted by a crash / unplug).</summary>
    public List<DeepScanSession> Resumable(string? sourcePath = null)
    {
        // A session still marked "running" at startup was interrupted.
        return _db.Query("SELECT * FROM deep_scan_sessions WHERE status IN ('running','paused','interrupted') AND (? IS NULL OR source_path=?) ORDER BY id DESC",
            Map, sourcePath, sourcePath);
    }

    public DeepScanSession? Get(long id) => _db.Query("SELECT * FROM deep_scan_sessions WHERE id=?", Map, id).FirstOrDefault();

    public void MarkRunningAsInterrupted() => _db.Execute("UPDATE deep_scan_sessions SET status='interrupted' WHERE status='running'");

    public void Delete(long id) => _db.Execute("DELETE FROM deep_scan_sessions WHERE id=?", id);

    private static DeepScanSession Map(SqliteRow r) => new()
    {
        Id = r.Long("id"), SourcePath = r.Str("source_path"), RangeStart = r.ULong("range_start"), RangeEnd = r.ULong("range_end"),
        Types = r.Str("types"), IncludeText = r.Bool("include_text"), NextOffset = r.ULong("next_offset"), Status = r.Str("status"),
        StartedUtc = DateTime.TryParse(r.Str("started"), CultureInfo.InvariantCulture, DateTimeStyles.RoundtripKind, out var a) ? a : default,
        UpdatedUtc = DateTime.TryParse(r.Str("updated"), CultureInfo.InvariantCulture, DateTimeStyles.RoundtripKind, out var b) ? b : default,
        Found = r.Long("found"),
    };
}
