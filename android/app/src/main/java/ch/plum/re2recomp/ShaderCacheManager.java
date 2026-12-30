package ch.plum.re2recomp;

import android.content.Context;
import android.content.pm.PackageInfo;
import android.os.Build;
import android.os.Process;
import android.util.Log;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.security.MessageDigest;
import java.util.ArrayDeque;
import java.util.Locale;
import java.util.Properties;

/**
 * Persistent, device/driver-scoped shader and DXVK cache layout.
 *
 * Mesa owns shader compilation and cache contents. This class preserves the
 * real cache produced by gameplay, separates DXVK backend formats, and keeps
 * expensive cache-size enumeration off the game startup path.
 */
final class ShaderCacheManager {
    private static final String TAG = "RE3ShaderCache";
    private static final int SCHEMA = 3;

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

    static Paths prepare(Context context, File userRoot, String driverMode,
                         String driverName, String driverLibrary) {
        String identity = Build.MANUFACTURER + "|" + Build.MODEL + "|" + Build.DEVICE
                + "|" + Build.HARDWARE + "|" + Build.BOARD
                + "|api=" + Build.VERSION.SDK_INT
                + "|os=" + safe(Build.FINGERPRINT)
                + "|app=" + appVersion(context)
                + "|driver=" + safe(driverMode)
                + "|" + safe(driverName) + "|" + safe(driverLibrary);
        String key = digest(identity).substring(0, 24);

        File root = new File(userRoot, "shader_cache");
        File scoped = new File(root, key);
        File mesa = new File(scoped, "mesa");
        File dxvk192 = new File(scoped, "dxvk_1.9.2");
        File dxvk269 = new File(scoped, "dxvk_2.6.9");
        if (!mkdirs(mesa) || !mkdirs(dxvk192) || !mkdirs(dxvk269)) {
            Log.e(TAG, "Unable to create persistent cache directories under " + scoped);
        }

        File manifest = new File(scoped, "cache.properties");
        Properties previous = readProperties(manifest);
        int warmupRuns = 0;
        try {
            if (identity.equals(previous.getProperty("device_driver_identity"))
                    && SCHEMA == Integer.parseInt(previous.getProperty("schema", "0"))) {
                warmupRuns = Math.max(0, Integer.parseInt(previous.getProperty("warmup_runs", "0")));
            }
        } catch (Exception e) {
            Log.w(TAG, "Cache metadata is incompatible; resetting warmup counter", e);
        }

        long previousMesaBytes = readLong(previous, "last_mesa_cache_bytes");
        long previous192Bytes = readLong(previous, "last_dxvk192_cache_bytes");
        long previous269Bytes = readLong(previous, "last_dxvk269_cache_bytes");
        warmupRuns++;
        writeManifest(manifest, identity, key, warmupRuns,
                previousMesaBytes, previous192Bytes, previous269Bytes);

        Log.i(TAG, "cache schema=" + SCHEMA + " key=" + key
                + " warmup=" + (previousMesaBytes > 0 ? "REUSING" : "COLD")
                + " session=" + warmupRuns
                + " lastScan mesa=" + previousMesaBytes + "B dxvk192=" + previous192Bytes
                + "B dxvk269=" + previous269Bytes + "B"
                + " (size scan runs in background; Mesa fills cache during real pipeline compilation)");

        refreshStatsAsync(manifest, mesa, dxvk192, dxvk269);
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

    private static long readLong(Properties p, String key) {
        try {
            return Math.max(0L, Long.parseLong(p.getProperty(key, "0")));
        } catch (Exception ignored) {
            return 0L;
        }
    }

    private static void writeManifest(File file, String identity, String key, int warmupRuns,
                                      long mesaBytes, long dxvk192Bytes, long dxvk269Bytes) {
        Properties p = new Properties();
        p.setProperty("schema", Integer.toString(SCHEMA));
        p.setProperty("cache_key", key);
        p.setProperty("device_driver_identity", identity);
        p.setProperty("mesa_cache_owner", "Mesa/Turnip runtime");
        p.setProperty("warmup_runs", Integer.toString(warmupRuns));
        p.setProperty("last_mesa_cache_bytes", Long.toString(mesaBytes));
        p.setProperty("last_dxvk192_cache_bytes", Long.toString(dxvk192Bytes));
        p.setProperty("last_dxvk269_cache_bytes", Long.toString(dxvk269Bytes));
        p.setProperty("last_seen_epoch_ms", Long.toString(System.currentTimeMillis()));
        p.setProperty("warmup", "Visit representative gameplay scenes; Mesa records compiled pipelines automatically");
        writePropertiesAtomic(file, p);
    }

    private static void refreshStatsAsync(File manifest, File mesa, File dxvk192, File dxvk269) {
        Thread worker = new Thread(() -> {
            try {
                Thread.sleep(3000L);
                Process.setThreadPriority(Process.THREAD_PRIORITY_BACKGROUND);
                long mesaBytes = directoryBytes(mesa);
                long dxvk192Bytes = directoryBytes(dxvk192);
                long dxvk269Bytes = directoryBytes(dxvk269);
                Properties p = readProperties(manifest);
                p.setProperty("last_mesa_cache_bytes", Long.toString(mesaBytes));
                p.setProperty("last_dxvk192_cache_bytes", Long.toString(dxvk192Bytes));
                p.setProperty("last_dxvk269_cache_bytes", Long.toString(dxvk269Bytes));
                p.setProperty("last_scan_epoch_ms", Long.toString(System.currentTimeMillis()));
                writePropertiesAtomic(manifest, p);
                Log.i(TAG, "background cache scan complete: mesa=" + mesaBytes
                        + "B dxvk192=" + dxvk192Bytes + "B dxvk269=" + dxvk269Bytes + "B");
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            } catch (Throwable t) {
                Log.w(TAG, "Background cache scan failed; gameplay is unaffected", t);
            }
        }, "RE3-ShaderCacheStats");
        worker.setDaemon(true);
        worker.start();
    }

    private static void writePropertiesAtomic(File file, Properties p) {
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

    private static long directoryBytes(File root) {
        ArrayDeque<File> pending = new ArrayDeque<>();
        pending.add(root);
        long total = 0;
        while (!pending.isEmpty()) {
            File dir = pending.removeLast();
            File[] entries = dir.listFiles();
            if (entries == null) continue;
            for (File entry : entries) {
                if (entry.isDirectory()) pending.add(entry);
                else total += Math.max(0L, entry.length());
            }
        }
        return total;
    }
}
