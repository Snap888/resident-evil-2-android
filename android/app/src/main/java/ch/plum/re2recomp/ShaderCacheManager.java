package ch.plum.re2recomp;

import android.content.Context;
import android.os.Build;
import android.util.Log;

import java.io.File;
import java.io.FileOutputStream;
import java.io.FileInputStream;
import java.security.MessageDigest;
import java.util.Properties;

/**
 * Persistent, device/driver-scoped shader and DXVK cache layout.
 *
 * Mesa owns compilation and the contents of its disk cache. This class does not
 * fabricate shader binaries: it preserves the real cache produced by gameplay,
 * scopes it to a stable device/driver identity, and keeps DXVK backend caches apart.
 */
final class ShaderCacheManager {
    private static final String TAG = "RE3ShaderCache";
    private static final int SCHEMA = 2;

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
                + "|" + Build.HARDWARE + "|" + Build.BOARD + "|" + Build.SOC_MODEL
                + "|api=" + Build.VERSION.SDK_INT + "|os=" + safe(Build.FINGERPRINT) + "|driver=" + safe(driverMode)
                + "|" + safe(driverName) + "|" + safe(driverLibrary);
        String key = digest(identity).substring(0, 24);
        File root = new File(userRoot, "shader_cache");
        File scoped = new File(root, key);
        File mesa = new File(scoped, "mesa");
        File dxvk192 = new File(scoped, "dxvk_1.9.2");
        File dxvk269 = new File(scoped, "dxvk_2.6.9");

        boolean ready = mkdirs(mesa) && mkdirs(dxvk192) && mkdirs(dxvk269);
        if (!ready) {
            Log.e(TAG, "Unable to create persistent cache directories under " + scoped);
            // Keep the same paths so native code can log/fail gracefully; never
            // redirect to Android's evictable cache directory.
        }

        long mesaBytes = directoryBytes(mesa);
        long d192Bytes = directoryBytes(dxvk192);
        long d269Bytes = directoryBytes(dxvk269);
        File manifest = new File(scoped, "cache.properties");
        int warmupRuns = readWarmupRuns(manifest, identity) + 1;
        writeManifest(manifest, identity, key, warmupRuns, mesaBytes);
        String warmupState = mesaBytes == 0 ? "COLD" : "REUSING";
        Log.i(TAG, "cache schema=" + SCHEMA + " key=" + key
                + " warmup=" + warmupState + " session=" + warmupRuns
                + " mesa=" + mesaBytes + "B dxvk192=" + d192Bytes
                + "B dxvk269=" + d269Bytes + "B"
                + " (Mesa fills this cache while real game pipelines are compiled)");
        return new Paths(mesa, dxvk192, dxvk269, key);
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
            for (byte b : bytes) out.append(String.format(java.util.Locale.ROOT, "%02x", b & 0xff));
            return out.toString();
        } catch (Exception e) {
            return Integer.toHexString(value.hashCode());
        }
    }

    private static int readWarmupRuns(File file, String identity) {
        Properties old = new Properties();
        if (!file.isFile()) return 0;
        try (FileInputStream in = new FileInputStream(file)) {
            old.load(in);
            if (!identity.equals(old.getProperty("device_driver_identity"))) return 0;
            return Math.max(0, Integer.parseInt(old.getProperty("warmup_runs", "0")));
        } catch (Exception e) {
            Log.w(TAG, "Cache metadata is unreadable; starting a fresh warmup counter", e);
            return 0;
        }
    }

    private static void writeManifest(File file, String identity, String key,
                                      int warmupRuns, long mesaBytes) {
        Properties p = new Properties();
        p.setProperty("schema", Integer.toString(SCHEMA));
        p.setProperty("cache_key", key);
        p.setProperty("device_driver_identity", identity);
        p.setProperty("mesa_cache_owner", "Mesa/Turnip runtime");
        p.setProperty("warmup_runs", Integer.toString(warmupRuns));
        p.setProperty("last_mesa_cache_bytes", Long.toString(mesaBytes));
        p.setProperty("last_seen_epoch_ms", Long.toString(System.currentTimeMillis()));
        p.setProperty("warmup", "Run representative gameplay scenes; Mesa records compiled pipelines automatically");
        File tmp = new File(file.getParentFile(), file.getName() + ".tmp");
        try (FileOutputStream out = new FileOutputStream(tmp)) {
            p.store(out, "Resident Evil 3 Android shader cache metadata");
            out.getFD().sync();
            if (file.exists() && !file.delete()) {
                Log.w(TAG, "Could not replace cache manifest " + file);
            }
            if (!tmp.renameTo(file)) Log.w(TAG, "Could not atomically install cache manifest " + file);
        } catch (Exception e) {
            Log.w(TAG, "Unable to write cache manifest", e);
            // Metadata failure must never prevent the game from starting.
            //noinspection ResultOfMethodCallIgnored
            tmp.delete();
        }
    }

    private static long directoryBytes(File dir) {
        File[] files = dir.listFiles();
        if (files == null) return 0;
        long total = 0;
        for (File f : files) {
            if (f.isDirectory()) total += directoryBytes(f);
            else total += Math.max(0, f.length());
        }
        return total;
    }
}
