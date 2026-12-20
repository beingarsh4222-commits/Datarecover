namespace ArshRecovery.Core.Services;

public enum DestinationStatus { Ok, Empty, NotFound, NotWritable, SameDisk, InsufficientSpace, InsideSource, Unknown }

public sealed record DestinationCheck(DestinationStatus Status, string Message)
{
    public bool IsOk => Status == DestinationStatus.Ok;
}

/// <summary>Abstraction over the file system so the rules are unit-testable.</summary>
public interface IDriveProbe
{
    bool DirectoryExists(string path);
    string? VolumeRoot(string path);            // "E:\\" or "/"
    long AvailableFreeSpace(string path);       // -1 unknown
    bool CanWrite(string directory);
}

public sealed class SystemDriveProbe : IDriveProbe
{
    public bool DirectoryExists(string p) => Directory.Exists(p);
    public string? VolumeRoot(string p) { try { return Path.GetPathRoot(Path.GetFullPath(p)); } catch (Exception) { return null; } }
    public long AvailableFreeSpace(string p)
    {
        try { return new DriveInfo(Path.GetPathRoot(Path.GetFullPath(p))!).AvailableFreeSpace; }
        catch (Exception) { return -1; }
    }
    public bool CanWrite(string dir)
    {
        try
        {
            string probe = Path.Combine(dir, $".arsh_write_test_{Guid.NewGuid():N}.tmp");
            using (new FileStream(probe, FileMode.CreateNew, FileAccess.Write, FileShare.None, 1, FileOptions.DeleteOnClose)) { }
            return true;
        }
        catch (Exception) { return false; }
    }
}

/// <summary>
/// Validates a recovery or imaging destination before anything is written.
/// The authoritative physical-disk comparison is done by the engine
/// (<see cref="Interop.DiskSource.CheckDestination"/>); this class adds the
/// user-facing checks and a fast mount-point comparison.
/// </summary>
public sealed class DestinationValidator(IDriveProbe probe)
{
    public DestinationCheck Validate(string? destination, IEnumerable<string> sourceMountPoints, string? sourceImagePath, ulong requiredBytes)
    {
        if (string.IsNullOrWhiteSpace(destination)) return new(DestinationStatus.Empty, "Choose a destination folder on a different drive.");
        string dest;
        try { dest = Path.GetFullPath(destination); }
        catch (Exception) { return new(DestinationStatus.NotFound, "The destination path is not valid."); }
        if (!probe.DirectoryExists(dest)) return new(DestinationStatus.NotFound, "The destination folder does not exist.");

        string? root = probe.VolumeRoot(dest);
        foreach (var m in sourceMountPoints)
        {
            if (string.IsNullOrWhiteSpace(m)) continue;
            string mount = Normalize(m);
            if (root is not null && string.Equals(Normalize(root), mount, StringComparison.OrdinalIgnoreCase))
                return new(DestinationStatus.SameDisk, $"The destination is on {m}, which belongs to the source disk. Recovering there could overwrite the files you are trying to recover.");
            if (dest.StartsWith(mount, StringComparison.OrdinalIgnoreCase) && mount.Length > 1)
                return new(DestinationStatus.SameDisk, $"The destination is inside {m}, which belongs to the source disk.");
        }
        if (!string.IsNullOrEmpty(sourceImagePath))
        {
            string img = Path.GetFullPath(sourceImagePath);
            if (string.Equals(img, dest, StringComparison.OrdinalIgnoreCase))
                return new(DestinationStatus.InsideSource, "The destination cannot be the source image itself.");
        }
        if (!probe.CanWrite(dest)) return new(DestinationStatus.NotWritable, "The destination folder is not writable.");
        long free = probe.AvailableFreeSpace(dest);
        if (free >= 0 && (ulong)free < requiredBytes + (64UL << 20))
            return new(DestinationStatus.InsufficientSpace, $"Not enough free space: {Formatting.Bytes(requiredBytes)} needed, {Formatting.Bytes(free)} available.");
        return new(DestinationStatus.Ok, "Destination is on a different disk and has enough free space.");
    }

    private static string Normalize(string p)
    {
        p = p.Replace('/', Path.DirectorySeparatorChar);
        if (!p.EndsWith(Path.DirectorySeparatorChar)) p += Path.DirectorySeparatorChar;
        return p;
    }
}
