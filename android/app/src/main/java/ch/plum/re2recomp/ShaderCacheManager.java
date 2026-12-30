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

        File scoped = new File(new File(userRoot, "shader_cache"), key);
        File mesa = new File(scoped, "mesa");
        File dxvk192 = new File(scoped, "dxvk_1.9.2");
        File dxvk269 = new File(scoped, "dxvk_2.6.9");
        if (!mkdirs(mesa) || !mkdirs(dxvk192) || !mkdirs(dxvk269)) {
            Log.e(TAG, "Unable to create persistent cache directories under " + scoped);
        }

        File manifest = new File(scoped, "cache.properties");
        Properties previous = readProperties(manifest);
        boolean sameIdentity = identity.equals(previous.getProperty("device_driver_identity"));
        int sessions = 0;
        try {
            if (sameIdentity && SCHEMA == Integer.parseInt(previous.getProperty("schema", "0"))) {
                sessions = Math.max(0, Integer.parseInt(previous.getProperty("launch_sessions", "0")));
            }
        } catch (Exception e) {
            Log.w(TAG, "Cache metadata is incompatible; resetting session counter", e);
        }
        sessions++;
        writeManifest(manifest, identity, key, sessions);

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

    private static void writeManifest(File file, String identity, String key, int sessions) {
        Properties p = new Properties();
        p.setProperty("schema", Integer.toString(SCHEMA));
        p.setProperty("cache_key", key);
        p.setProperty("device_driver_identity", identity);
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
