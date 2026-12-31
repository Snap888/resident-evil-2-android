package ch.plum.re2recomp;

import android.util.Log;

import java.io.File;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Comparator;
import java.util.HashSet;
import java.util.List;
import java.util.Set;

/**
 * Bounds persistent graphics caches without touching game data, saves or JIT code.
 * The quota is shared by DXVK state/pipeline, Mesa/Vulkan shader and texture-cache
 * directories. PAK and JIT caches have independent policies.
 */
final class GraphicsCacheQuota {
    private static final String TAG = "RE2CacheQuota";
    static final long MAX_BYTES = 35L * 1024L * 1024L * 1024L;

    private GraphicsCacheQuota() { }

    private static final class Entry {
        final File file;
        final long size;
        final long modified;

        Entry(File file) {
            this.file = file;
            this.size = Math.max(0L, file.length());
            this.modified = file.lastModified();
        }
    }

    static void enforce(File userDir, File appCacheDir) {
        if (userDir == null || appCacheDir == null) return;

        File[] roots = new File[] {
            new File(userDir, "dxvk_cache"),
            new File(userDir, "dxvk269_cache"),
            new File(userDir, "mesa_cache"),
            new File(userDir, "texture_cache"),
            new File(userDir, "vk_pipeline_cache"),
            new File(userDir, "vk_pipeline.cache"),
            new File(userDir, "vulkan_cache"),
            new File(userDir, "shader_cache"),
            new File(userDir, "pipeline_cache"),
            new File(userDir, "app_process64.dxvk-cache"),
            new File(appCacheDir, "mesa_cache"),
            new File(appCacheDir, "texture_cache"),
            new File(appCacheDir, "vk_pipeline_cache"),
            new File(appCacheDir, "vulkan_cache"),
            new File(appCacheDir, "shader_cache")
        };

        List<Entry> entries = new ArrayList<>();
        Set<String> visited = new HashSet<>();
        long total = 0L;
        for (File root : roots) {
            if (!root.exists() || (!root.isDirectory() && !root.isFile())) continue;
            total = collect(root, entries, visited, total);
        }

        long before = total;
        if (total > MAX_BYTES) {
            Collections.sort(entries, Comparator.comparingLong(e -> e.modified));
            int removed = 0;
            for (Entry entry : entries) {
                if (total <= MAX_BYTES) break;
                if (entry.file.delete()) {
                    total = Math.max(0L, total - entry.size);
                    removed++;
                }
            }
            Log.i(TAG, "graphics cache quota: before=" + (before >> 20)
                    + " MiB after=" + (total >> 20) + " MiB limit=35840 MiB"
                    + " removedFiles=" + removed);
            if (total > MAX_BYTES) {
                Log.w(TAG, "graphics cache remains above quota; some cache files could not be removed");
            }
        } else {
            Log.i(TAG, "graphics cache usage=" + (total >> 20) + " MiB / 35840 MiB");
        }
    }

    private static long collect(File file, List<Entry> entries, Set<String> visited, long total) {
        // Never follow a cache symlink: a stale or malicious link could make quota
        // accounting walk outside the app cache and delete unrelated user files.
        try {
            if (Files.isSymbolicLink(file.toPath())) return total;
        } catch (Exception ignored) {
            return total;
        }
        final String canonical;
        try {
            canonical = file.getCanonicalPath();
        } catch (Exception ignored) {
            return total;
        }
        if (!visited.add(canonical)) return total;

        if (file.isFile()) {
            Entry entry = new Entry(file);
            entries.add(entry);
            if (Long.MAX_VALUE - total < entry.size) return Long.MAX_VALUE;
            return total + entry.size;
        }
        if (!file.isDirectory()) return total;
        File[] children = file.listFiles();
        if (children == null) return total;
        for (File child : children) total = collect(child, entries, visited, total);
        return total;
    }
}
