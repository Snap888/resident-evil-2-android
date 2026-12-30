package ch.plum.re2recomp;

import android.util.Log;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Comparator;
import java.util.List;
import java.util.Locale;
import java.util.Properties;

/**
 * On-device cache builder/preloader.
 *
 * Builds a bounded inventory of the existing device-scoped Mesa/DXVK cache
 * payloads and primes the Android page cache before DXVK creates its Vulkan
 * device. It never fabricates Vulkan cache data or rewrites driver-owned blobs.
 * Actual missing game pipelines are compiled by DXVK/Turnip when the game
 * creates the matching pipelines.
 */
final class ShaderCachePrewarmer {
    private static final String TAG = "RE3CachePrewarm";
    private static final int BUFFER = 256 * 1024;
    private static final long MAX_PRELOAD_BYTES = 96L * 1024L * 1024L;
    private static final int MAX_FILES = 4096;

    private ShaderCachePrewarmer() { }

    static long[] buildAndPrewarm(ShaderCacheManager.Paths paths, String backend) {
        long started = android.os.SystemClock.elapsedRealtime();
        List<File> files = new ArrayList<>();
        addIfPresent(files, new File(paths.activeDxvk(backend), "vk_pipeline.cache"));
        addIfPresent(files, new File(paths.activeDxvk(backend), "app_process64.dxvk-cache"));
        collect(paths.mesa, files, MAX_FILES);
        collect(paths.activeDxvk(backend), files, MAX_FILES);
        Collections.sort(files, new Comparator<File>() {
            @Override public int compare(File a, File b) {
                int priority = Integer.compare(priority(a), priority(b));
                if (priority != 0) return priority;
                return Long.compare(b.lastModified(), a.lastModified());
            }
        });

        long bytes = 0L;
        int loaded = 0, skipped = 0;
        MessageDigest digest;
        try { digest = MessageDigest.getInstance("SHA-256"); }
        catch (Exception e) {
            Log.w(TAG, "SHA-256 unavailable; cache prewarm skipped", e);
            return new long[] { 0, 0, 0 };
        }
        byte[] buffer = new byte[BUFFER];
        Properties catalog = new Properties();
        catalog.setProperty("schema", "1");
        catalog.setProperty("cache_key", paths.key);
        catalog.setProperty("backend", backend);
        catalog.setProperty("mode", "read-only-page-cache-preload");
        for (File file : files) {
            if (!file.isFile() || file.length() <= 0L) { skipped++; continue; }
            if (bytes >= MAX_PRELOAD_BYTES) { skipped++; continue; }
            long remaining = MAX_PRELOAD_BYTES - bytes;
            long readBytes = 0L;
            digest.reset();
            try (FileInputStream in = new FileInputStream(file)) {
                int n;
                while (readBytes < remaining && (n = in.read(buffer, 0,
                        (int)Math.min((long)buffer.length, remaining - readBytes))) > 0) {
                    digest.update(buffer, 0, n);
                    readBytes += n;
                }
                if (readBytes == file.length()) {
                    catalog.setProperty("file." + loaded + ".path", relative(paths, file));
                    catalog.setProperty("file." + loaded + ".bytes", Long.toString(readBytes));
                    catalog.setProperty("file." + loaded + ".sha256", hex(digest.digest()));
                    loaded++;
                } else {
                    skipped++;
                }
                bytes += readBytes;
            } catch (IOException e) {
                skipped++;
                Log.w(TAG, "Unable to prewarm " + file.getName(), e);
            }
            if (loaded >= MAX_FILES) break;
        }
        catalog.setProperty("file_count", Integer.toString(loaded));
        catalog.setProperty("preloaded_bytes", Long.toString(bytes));
        catalog.setProperty("skipped_files", Integer.toString(skipped));
        catalog.setProperty("created_epoch_ms", Long.toString(System.currentTimeMillis()));
        File target = new File(new File(paths.mesa.getParentFile(), "warmup_catalog.properties"));
        File tmp = new File(target.getParentFile(), target.getName() + ".tmp");
        try (FileOutputStream out = new FileOutputStream(tmp)) {
            catalog.store(out, "RE2 Android on-device cache inventory");
            out.getFD().sync();
            android.system.Os.rename(tmp.getAbsolutePath(), target.getAbsolutePath());
        } catch (Exception e) {
            // Catalog failure must never prevent game startup.
            //noinspection ResultOfMethodCallIgnored
            tmp.delete();
            Log.w(TAG, "Unable to persist warmup catalog", e);
        }
        long elapsed = android.os.SystemClock.elapsedRealtime() - started;
        Log.i(TAG, "on-device cache builder complete key=" + paths.key
                + " backend=" + backend + " files=" + loaded + " skipped=" + skipped
                + " bytes=" + bytes + " elapsedMs=" + elapsed
                + " (read-only preload; no synthetic Vulkan pipelines created)");
        return new long[] { loaded, bytes, elapsed };
    }

    private static int priority(File file) {
        String name = file.getName();
        if ("vk_pipeline.cache".equals(name)) return 0;
        if (name.endsWith(".dxvk-cache")) return 1;
        if (file.getParentFile() != null && file.getParentFile().getName().equals("mesa")) return 2;
        return 3;
    }

    private static void addIfPresent(List<File> out, File file) {
        if (file.isFile() && file.length() > 0L && !out.contains(file)) out.add(file);
    }

    private static void collect(File root, List<File> out, int limit) {
        if (root == null || !root.isDirectory() || out.size() >= limit) return;
        File[] children = root.listFiles();
        if (children == null) return;
        for (File child : children) {
            if (out.size() >= limit) return;
            if (java.nio.file.Files.isSymbolicLink(child.toPath())) continue;
            if (child.isDirectory()) collect(child, out, limit);
            else if (child.isFile() && !child.getName().endsWith(".tmp")
                    && !child.getName().endsWith(".importing") && !out.contains(child)) out.add(child);
        }
    }

    private static String relative(ShaderCacheManager.Paths paths, File file) {
        try {
            String root = paths.mesa.getParentFile().getCanonicalPath() + File.separator;
            String path = file.getCanonicalPath();
            return path.startsWith(root) ? path.substring(root.length()).replace(File.separatorChar, '/') : file.getName();
        } catch (IOException e) { return file.getName(); }
    }

    private static String hex(byte[] bytes) {
        StringBuilder out = new StringBuilder(bytes.length * 2);
        for (byte b : bytes) out.append(String.format(Locale.ROOT, "%02x", b & 0xff));
        return out.toString();
    }
}
