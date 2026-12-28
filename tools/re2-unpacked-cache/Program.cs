using System.Security.Cryptography;
using System.Text.Json;
using IntelOrca.Biohazard.REE.Package;

static string Arg(string[] args, string key, string? fallback = null)
{
    var i = Array.IndexOf(args, key);
    if (i < 0) return fallback ?? throw new ArgumentException($"Missing {key}");
    if (i + 1 >= args.Length) throw new ArgumentException($"Missing value for {key}");
    return args[i + 1];
}
static string Fingerprint(string game)
{
    using var sha = SHA256.Create();
    foreach (var file in Directory.EnumerateFiles(game, "*.pak", SearchOption.AllDirectories)
                 .OrderBy(x => x, StringComparer.OrdinalIgnoreCase))
    {
        var fi = new FileInfo(file);
        var row = $"{Path.GetRelativePath(game, file).Replace('\\','/')}|{fi.Length}|{fi.LastWriteTimeUtc.Ticks}\n";
        sha.TransformBlock(System.Text.Encoding.UTF8.GetBytes(row), 0, System.Text.Encoding.UTF8.GetByteCount(row), null, 0);
    }
    sha.TransformFinalBlock(Array.Empty<byte>(), 0, 0);
    return Convert.ToHexString(sha.Hash!).ToLowerInvariant();
}
static string SafeOutputPath(string root, string relative)
{
    relative = relative.Replace('\\', '/').TrimStart('/');
    if (relative.Split('/').Any(p => p == ".." || p.Length == 0))
        throw new InvalidDataException($"Unsafe resource path: {relative}");
    var full = Path.GetFullPath(Path.Combine(root, relative.Replace('/', Path.DirectorySeparatorChar)));
    var prefix = Path.GetFullPath(root) + Path.DirectorySeparatorChar;
    if (!full.StartsWith(prefix, StringComparison.Ordinal))
        throw new InvalidDataException($"Resource escapes cache root: {relative}");
    return full;
}

try
{
    var game = Path.GetFullPath(Arg(args, "--game"));
    var cache = Path.GetFullPath(Arg(args, "--cache"));
    var list = Path.GetFullPath(Arg(args, "--list"));
    var force = args.Contains("--force", StringComparer.Ordinal);
    if (!File.Exists(Path.Combine(game, "re_chunk_000.pak")))
        throw new FileNotFoundException("re_chunk_000.pak not found in game root.");
    if (!File.Exists(list)) throw new FileNotFoundException("RE2 project path list not found.", list);

    Directory.CreateDirectory(cache);
    var fingerprint = Fingerprint(game);
    var manifestPath = Path.Combine(cache, "manifest.json");
    var markerPath = Path.Combine(cache, "source-fingerprint.txt");
    if (!force && File.Exists(markerPath) && File.ReadAllText(markerPath).Trim() == fingerprint &&
        File.Exists(manifestPath))
    {
        Console.WriteLine("CACHE UP-TO-DATE: source PAK fingerprint unchanged; no extraction or archive copies.");
        return 0;
    }

    var paths = File.ReadLines(list).Select(x => x.Trim()).Where(x => x.Length > 0 && !x.StartsWith("#"))
        .Distinct(StringComparer.OrdinalIgnoreCase).ToArray();
    Console.WriteLine($"RE2 unpacked resource cache: {paths.Length:N0} known paths");
    Console.WriteLine("Opening layered PAK set (base + patches + DLC); archives are read in place.");

    using var paks = new RePakCollection(game);
    var entries = new List<object>();
    long totalBytes = 0;
    var extracted = 0;
    var missing = 0;
    var errors = 0;
    var started = DateTime.UtcNow;

    for (var i = 0; i < paths.Length; i++)
    {
        var rel = paths[i];
        try
        {
            var data = paks.GetEntryData(rel);
            if (data is null) { missing++; continue; }
            var output = SafeOutputPath(cache, rel);
            Directory.CreateDirectory(Path.GetDirectoryName(output)!);
            var temp = output + ".partial";
            await File.WriteAllBytesAsync(temp, data);
            File.Move(temp, output, true);
            var hash = Convert.ToHexString(SHA256.HashData(data)).ToLowerInvariant();
            entries.Add(new { path = rel, size = data.LongLength, sha256 = hash });
            totalBytes += data.LongLength;
            extracted++;
        }
        catch (Exception ex)
        {
            errors++;
            Console.Error.WriteLine($"ERROR {rel}: {ex.Message}");
        }

        if ((i + 1) % 500 == 0 || i + 1 == paths.Length)
        {
            var pct = (i + 1) * 100.0 / paths.Length;
            Console.WriteLine($"[{pct,6:F2}%] paths={i + 1:N0}/{paths.Length:N0} extracted={extracted:N0} missing={missing:N0} errors={errors:N0} output={totalBytes / 1073741824.0:F2} GiB");
        }
    }

    var manifest = new
    {
        format = "re2-unpacked-resource-cache-v1",
        created_utc = DateTime.UtcNow,
        source_fingerprint = fingerprint,
        source_game = game,
        path_list = "RE2_STM_Release.list",
        extraction = new { known_paths = paths.Length, extracted, missing, errors, bytes = totalBytes },
        entries
    };
    var json = JsonSerializer.Serialize(manifest, new JsonSerializerOptions { WriteIndented = true });
    var manifestTemp = manifestPath + ".partial";
    await File.WriteAllTextAsync(manifestTemp, json);
    File.Move(manifestTemp, manifestPath, true);
    await File.WriteAllTextAsync(markerPath, fingerprint + Environment.NewLine);

    Console.WriteLine($"DONE: extracted={extracted:N0}, missing={missing:N0}, errors={errors:N0}, size={totalBytes / 1073741824.0:F2} GiB, elapsed={(DateTime.UtcNow - started).TotalMinutes:F1} min");
    Console.WriteLine("NOTE: this creates decoded loose resources. It does NOT yet replace the game's internal RE Engine PAK reader.");
    return errors == 0 ? 0 : 2;
}
catch (Exception ex)
{
    Console.Error.WriteLine("FATAL: " + ex);
    return 1;
}
