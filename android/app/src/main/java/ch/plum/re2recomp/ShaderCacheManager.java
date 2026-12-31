package ch.plum.re2recomp;

import android.content.Context;
import android.content.pm.PackageInfo;
import android.os.Build;
import android.util.Log;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.security.MessageDigest;
import java.util.Locale;
import java.util.Properties;

/**
 * Persistent, device/driver-scoped shader and DXVK cache layout.
 *
 * Mesa owns shader compilation and cache contents. This class preserves the
 * real cache produced by gameplay, separates DXVK backend formats, and avoids
 * walking cache directories during startup or gameplay.
 */
final class ShaderCacheManager {
    private static final String TAG = "RE3ShaderCache";
    private static final int SCHEMA = 4;

    static final class Paths {
        final File mesa;
        final File dxvk192;
        final File dxvk269;
        final String key;

        Paths(File mesa, File dxvk192, File dxvk269, String key) {
            this.mesa = mesa;
            this.dxvk192 = dxvk192;
            this.dxvk269 = dxvk269;
            this.key = key;
        }

        File activeDxvk(String backend) {
            return "2.6.9".equals(backend) ? dxvk269 : dxvk192;
        }
    }

    private ShaderCacheManager() { }

    static String cacheKey(String driverMode, String driverName, String driverLibrary) {
        String identity = Build.MANUFACTURER + "|" + Build.MODEL + "|" + Build.DEVICE
                + "|" + Build.HARDWARE + "|" + Build.BOARD
                + "|api=" + Build.VERSION.SDK_INT
                + "|os=" + safe(Build.FINGERPRINT)
                + "|driver=" + safe(driverMode)
                + "|" + safe(driverName) + "|" + safe(driverLibrary);
        return digest(identity).substring(0, 24);
    }

    static Paths prepare(Context context, File userRoot, String driverMode,
                         String driverName, String driverLibrary) {
        String app = appVersion(context);
        String deviceDriver = Build.MANUFACTURER + "|" + Build.MODEL + "|" + Build.DEVICE
                + "|" + Build.HARDWARE + "|" + Build.BOARD
                + "|api=" + Build.VERSION.SDK_INT
                + "|os=" + safe(Build.FINGERPRINT)
                + "|driver=" + safe(driverMode)
                + "|" + safe(driverName) + "|" + safe(driverLibrary);
        // Keep cache identity independent of app version so ordinary APK updates
        // do not discard valid driver-owned shader/pipeline caches.
        String identity = deviceDriver;
        String legacyIdentity = Build.MANUFACTURER + "|" + Build.MODEL + "|" + Build.DEVICE
                + "|" + Build.HARDWARE + "|" + Build.BOARD
                + "|api=" + Build.VERSION.SDK_INT
                + "|os=" + safe(Build.FINGERPRINT)
                + "|app=" + app
                + "|driver=" + safe(driverMode)
                + "|" + safe(driverName) + "|" + safe(driverLibrary);
        String key = cacheKey(driverMode, driverName, driverLibrary);
        String legacyKey = digest(legacyIdentity).substring(0, 24);

        File cacheRoot = new File(userRoot, "shader_cache");
        File scoped = new File(cacheRoot, key);
        File legacyScoped = new File(cacheRoot, legacyKey);
        boolean migrated = false;
        if (!scoped.exists()) {
            File source = legacyScoped.isDirectory()
                    ? legacyScoped : findLegacyNamespace(cacheRoot, identity, key);
            if (source != null && source.isDirectory()) migrated = source.renameTo(scoped);
        }
        File mesa = new File(scoped, "mesa");
        File dxvk192 = new File(scoped, "dxvk_1.9.2");
        File dxvk269 = new File(scoped, "dxvk_2.6.9");
        if (!mkdirs(mesa) || !mkdirs(dxvk192) || !mkdirs(dxvk269)) {
            Log.e(TAG, "Unable to create persistent cache directories under " + scoped);
        }

        File manifest = new File(scoped, "cache.properties");
        Properties previous = readProperties(manifest);
        String previousIdentity = previous.getProperty("device_driver_identity");
        boolean sameIdentity = identity.equals(previousIdentity)
                || identity.equals(normalizeLegacyIdentity(previousIdentity));
        int sessions = 0;
        try {
            if (sameIdentity && SCHEMA == Integer.parseInt(previous.getProperty("schema", "0"))) {
                sessions = Math.max(0, Integer.parseInt(previous.getProperty("launch_sessions", "0")));
            }
        } catch (Exception e) {
            Log.w(TAG, "Cache metadata is incompatible; resetting session counter", e);
        }
        sessions++;
        writeManifest(manifest, identity, key, sessions, app);
        // Keep the two DXVK cache layers visible independently. vk_pipeline.cache
        // is our persisted VkPipelineCache blob; *.dxvk-cache is DXVK's state cache.
        // Neither is interchangeable with the game's optional NVSP/SPIR-V blobs.
        logCacheFile("DXVK192_VULKAN_PIPELINE", new File(dxvk192, "vk_pipeline.cache"));
        logCacheFile("DXVK192_STATE", new File(dxvk192, "app_process64.dxvk-cache"));
        logCacheFile("DXVK269_VULKAN_PIPELINE", new File(dxvk269, "vk_pipeline.cache"));
        logCacheFile("DXVK269_STATE", new File(dxvk269, "app_process64.dxvk-cache"));
        Log.i(TAG, "cache reuse policy: driver/device scoped; DXVK state and Vulkan pipeline caches tracked separately; appVersion=" + app
                + " migratedLegacyNamespace=" + migrated
                + "; Vulkan exposes no reliable per-pipeline cache hit/miss counters");

        Log.i(TAG, "cache schema=" + SCHEMA + " key=" + key
                + " namespace=" + (sameIdentity ? "REUSED" : "NEW")
                + " launchSession=" + sessions
                + " Mesa=" + mesa.getAbsolutePath()
                + " DXVK192=" + dxvk192.getAbsolutePath()
                + " DXVK269=" + dxvk269.getAbsolutePath()
                + " (no directory scan; Mesa populates cache during real pipeline compilation)");
        return new Paths(mesa, dxvk192, dxvk269, key);
    }

    private static String appVersion(Context context) {
        try {
            PackageInfo info = context.getPackageManager().getPackageInfo(context.getPackageName(), 0);
            long code = Build.VERSION.SDK_INT >= 28 ? info.getLongVersionCode() : info.versionCode;
            return safe(info.versionName) + "(" + code + ")";
        } catch (Exception e) {
            Log.w(TAG, "Unable to read app version for cache fingerprint", e);
            return "unknown";
        }
    }

    private static boolean mkdirs(File dir) {
        return dir.isDirectory() || (dir.mkdirs() && dir.isDirectory());
    }

    private static String safe(String value) {
        return value == null ? "unknown" : value.trim();
    }

    private static String digest(String value) {
        try {
            byte[] bytes = MessageDigest.getInstance("SHA-256").digest(value.getBytes("UTF-8"));
            StringBuilder out = new StringBuilder(bytes.length * 2);
            for (byte b : bytes) out.append(String.format(Locale.ROOT, "%02x", b & 0xff));
            return out.toString();
        } catch (Exception e) {
            return Integer.toHexString(value.hashCode());
        }
    }

    private static Properties readProperties(File file) {
        Properties p = new Properties();
        if (!file.isFile()) return p;
        try (FileInputStream in = new FileInputStream(file)) {
            p.load(in);
        } catch (Exception e) {
            Log.w(TAG, "Unable to read cache metadata", e);
        }
        return p;
    }

    private static String normalizeLegacyIdentity(String value) {
        if (value == null) return "";
        int app = value.indexOf("|app=");
        int driver = app >= 0 ? value.indexOf("|driver=", app) : -1;
        return app >= 0 && driver > app
                ? value.substring(0, app) + value.substring(driver) : value;
    }

    // Migrate the prior app-version-scoped namespace without scanning cache blobs.
    // Only tiny manifest files are read; shader/pipeline data is never walked.
    private static File findLegacyNamespace(File root, String identity, String currentKey) {
        File[] entries = root.listFiles();
        if (entries == null) return null;
        File best = null;
        long newest = Long.MIN_VALUE;
        for (File entry : entries) {
            if (!entry.isDirectory() || currentKey.equals(entry.getName())) continue;
            Properties p = readProperties(new File(entry, "cache.properties"));
            if (!identity.equals(normalizeLegacyIdentity(
                    p.getProperty("device_driver_identity")))) continue;
            long seen = 0L;
            try { seen = Long.parseLong(p.getProperty("last_seen_epoch_ms", "0")); }
            catch (NumberFormatException ignored) { }
            if (best == null || seen > newest) {
                best = entry;
                newest = seen;
            }
        }
        return best;
    }

    private static void logCacheFile(String label, File file) {
        String kind = file.getName().endsWith(".dxvk-cache")
                ? "DXVK state cache" : "Vulkan pipeline cache";
        if (file.isFile()) {
            Log.i(TAG, label + " " + kind + " present bytes=" + file.length()
                    + " modifiedEpochMs=" + file.lastModified());
        } else {
            Log.i(TAG, label + " " + kind + " absent");
        }
    }

    private static void writeManifest(File file, String identity, String key, int sessions, String app) {
        Properties p = new Properties();
        p.setProperty("schema", Integer.toString(SCHEMA));
        p.setProperty("cache_key", key);
        p.setProperty("device_driver_identity", identity);
        p.setProperty("last_app_version", app);
        p.setProperty("mesa_cache_owner", "Mesa/Turnip runtime");
        p.setProperty("launch_sessions", Integer.toString(sessions));
        p.setProperty("last_seen_epoch_ms", Long.toString(System.currentTimeMillis()));
        p.setProperty("warmup", "Visit representative gameplay scenes; Mesa records compiled pipelines automatically");
        File tmp = new File(file.getParentFile(), file.getName() + ".tmp");
        try (FileOutputStream out = new FileOutputStream(tmp)) {
            p.store(out, "Resident Evil 3 Android shader cache metadata");
            out.getFD().sync();
            android.system.Os.rename(tmp.getAbsolutePath(), file.getAbsolutePath());
        } catch (Exception e) {
            Log.w(TAG, "Unable to atomically persist cache metadata", e);
            //noinspection ResultOfMethodCallIgnored
            tmp.delete();
        }
    }
}
