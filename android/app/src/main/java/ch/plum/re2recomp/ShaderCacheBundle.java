package ch.plum.re2recomp;

import android.util.Log;
import java.io.*;
import java.security.MessageDigest;
import java.util.*;
import java.util.zip.*;

/** Verified export/import for device-and-driver-scoped Mesa and DXVK cache files. */
final class ShaderCacheBundle {
    private static final String TAG = "RE3ShaderBundle";
    private static final int SCHEMA = 1, MAX_FILES = 20000, BUFFER = 256 * 1024;
    private static final long MAX_BYTES = 2L << 30;
    private static final class Meta {
        final long size; final String sha;
        Meta(long size, String sha) { this.size = size; this.sha = sha; }
    }
    private ShaderCacheBundle() { }

    static long[] export(File userRoot, String cacheKey, OutputStream destination) throws IOException {
        File root = new File(new File(userRoot, "shader_cache"), cacheKey);
        if (!root.isDirectory()) throw new IOException("No cache namespace exists for this driver yet");
        List<File> files = new ArrayList<>();
        collect(root, root, files);
        boolean hasCachePayload = false;
        for (File file : files) if (!"cache.properties".equals(relative(root, file))) hasCachePayload = true;
        if (!hasCachePayload) throw new IOException("No Mesa or DXVK cache files found; play scenes first");
        if (files.size() > MAX_FILES) throw new IOException("Cache contains too many files");
        Properties manifest = new Properties();
        manifest.setProperty("schema", Integer.toString(SCHEMA));
        manifest.setProperty("cache_key", cacheKey);
        manifest.setProperty("file_count", Integer.toString(files.size()));
        long total = 0;
        for (int i = 0; i < files.size(); i++) {
            File file = files.get(i);
            String relative = relative(root, file);
            long size = file.length(); total = checkedAdd(total, size);
            if (total > MAX_BYTES) throw new IOException("Cache bundle exceeds the 2 GiB export limit");
            manifest.setProperty("file." + i + ".path", relative);
            manifest.setProperty("file." + i + ".size", Long.toString(size));
            manifest.setProperty("file." + i + ".sha256", sha256(file));
        }
        if (total <= 0) throw new IOException("Shader cache bundle is empty");
        ZipOutputStream zip = new ZipOutputStream(new BufferedOutputStream(destination, BUFFER));
        zip.setLevel(1);
        zip.putNextEntry(new ZipEntry("bundle.properties"));
        manifest.store(zip, "RE3 Android shader cache bundle");
        zip.closeEntry();
        byte[] buffer = new byte[BUFFER];
        for (File file : files) {
            zip.putNextEntry(new ZipEntry(relative(root, file)));
            try (InputStream in = new BufferedInputStream(new FileInputStream(file), BUFFER)) {
                int n; while ((n = in.read(buffer)) != -1) zip.write(buffer, 0, n);
            }
            zip.closeEntry();
        }
        zip.finish(); zip.flush();
        Log.i(TAG, "exported cache bundle key=" + cacheKey + " files=" + files.size() + " bytes=" + total);
        return new long[] { files.size(), total };
    }

    static long[] importBundle(File userRoot, String expectedKey, InputStream source) throws IOException {
        File cacheRoot = new File(userRoot, "shader_cache");
        if (!cacheRoot.isDirectory() && !cacheRoot.mkdirs()) throw new IOException("Cannot create shader cache directory");
        File target = new File(cacheRoot, expectedKey);
        File stage = new File(cacheRoot, expectedKey + ".importing");
        File backup = new File(cacheRoot, expectedKey + ".backup");
        deleteTree(stage);
        if (!stage.mkdirs()) throw new IOException("Cannot create staging directory");
        long total = 0; int extracted = 0; boolean installed = false;
        try (ZipInputStream zip = new ZipInputStream(new BufferedInputStream(source, BUFFER))) {
            ZipEntry first = zip.getNextEntry();
            if (first == null || !"bundle.properties".equals(first.getName())) throw new IOException("Missing bundle manifest");
            Properties manifest = new Properties();
            manifest.load(new BoundedInputStream(zip, 8L * 1024L * 1024L));
            zip.closeEntry();
            if (!Integer.toString(SCHEMA).equals(manifest.getProperty("schema"))) throw new IOException("Unsupported shader bundle schema");
            if (!expectedKey.equals(manifest.getProperty("cache_key"))) throw new IOException("Incompatible GPU/driver cache identity");
            int count;
            try { count = Integer.parseInt(manifest.getProperty("file_count", "0")); }
            catch (NumberFormatException e) { throw new IOException("Invalid bundle file count"); }
            if (count < 1 || count > MAX_FILES) throw new IOException("Invalid bundle file count");
            Map<String, Meta> expected = new HashMap<>();
            for (int i = 0; i < count; i++) {
                String path = manifest.getProperty("file." + i + ".path");
                String sizeText = manifest.getProperty("file." + i + ".size");
                String sha = manifest.getProperty("file." + i + ".sha256");
                validatePath(path);
                long size;
                try { size = Long.parseLong(sizeText); }
                catch (Exception e) { throw new IOException("Invalid file size in bundle manifest"); }
                if (size < 0 || size > MAX_BYTES || sha == null || !sha.matches("[0-9a-f]{64}"))
                    throw new IOException("Invalid file metadata in bundle manifest");
                if (expected.put(path, new Meta(size, sha)) != null) throw new IOException("Duplicate path in bundle manifest");
            }
            if (!expected.containsKey("cache.properties")) throw new IOException("Bundle has no cache identity manifest");
            byte[] buffer = new byte[BUFFER]; ZipEntry entry;
            while ((entry = zip.getNextEntry()) != null) {
                if (entry.isDirectory()) { zip.closeEntry(); continue; }
                String name = entry.getName(); validatePath(name);
                Meta meta = expected.get(name);
                if (meta == null) throw new IOException("Unexpected file in bundle: " + name);
                File out = new File(stage, name);
                File canonicalRoot = stage.getCanonicalFile(), canonicalOut = out.getCanonicalFile();
                if (!canonicalOut.getPath().startsWith(canonicalRoot.getPath() + File.separator)) throw new IOException("Unsafe archive path");
                File parent = out.getParentFile();
                if (!parent.isDirectory() && !parent.mkdirs()) throw new IOException("Cannot create cache directory");
                MessageDigest digest = digest(); long written = 0;
                try (OutputStream os = new BufferedOutputStream(new FileOutputStream(out), BUFFER)) {
                    int n; while ((n = zip.read(buffer)) != -1) {
                        written = checkedAdd(written, n); total = checkedAdd(total, n);
                        if (total > MAX_BYTES || written > meta.size) throw new IOException("Shader bundle exceeds declared size limit");
                        digest.update(buffer, 0, n); os.write(buffer, 0, n);
                    }
                }
                if (written != meta.size || !hex(digest.digest()).equals(meta.sha)) throw new IOException("Checksum/size mismatch: " + name);
                expected.remove(name); extracted++; zip.closeEntry();
            }
            if (!expected.isEmpty()) throw new IOException("Bundle is incomplete: " + expected.size() + " files missing");
            Properties cacheManifest = new Properties();
            try (InputStream in = new FileInputStream(new File(stage, "cache.properties"))) { cacheManifest.load(in); }
            if (!expectedKey.equals(cacheManifest.getProperty("cache_key"))) throw new IOException("Cache manifest identity does not match this device/driver");
            if (extracted != count) throw new IOException("Bundle entry count mismatch");
            deleteTree(backup);
            if (target.exists() && !target.renameTo(backup)) throw new IOException("Cannot move current cache namespace aside");
            if (!stage.renameTo(target)) {
                if (backup.exists()) backup.renameTo(target);
                throw new IOException("Cannot atomically install imported cache");
            }
            installed = true; deleteTree(backup);
            Log.i(TAG, "installed cache bundle key=" + expectedKey + " files=" + extracted + " bytes=" + total);
            return new long[] { extracted, total };
        } finally { if (!installed) deleteTree(stage); }
    }

    private static void collect(File root, File dir, List<File> out) throws IOException {
        File[] children = dir.listFiles();
        if (children == null) throw new IOException("Cannot enumerate shader cache directory");
        Arrays.sort(children, (a, b) -> a.getName().compareTo(b.getName()));
        for (File child : children) {
            if (java.nio.file.Files.isSymbolicLink(child.toPath())) continue;
            if (child.isDirectory()) collect(root, child, out);
            else if (child.isFile() && !child.getName().endsWith(".tmp") && !child.getName().endsWith(".importing")) {
                validatePath(relative(root, child)); out.add(child);
                if (out.size() > MAX_FILES) throw new IOException("Cache contains too many files");
            }
        }
    }
    private static String relative(File root, File file) throws IOException {
        String base = root.getCanonicalPath() + File.separator, path = file.getCanonicalPath();
        if (!path.startsWith(base)) throw new IOException("Cache file escaped its namespace");
        return path.substring(base.length()).replace(File.separatorChar, '/');
    }
    private static void validatePath(String path) throws IOException {
        if (path == null || path.isEmpty() || path.startsWith("/") || path.indexOf('\\') >= 0
                || path.indexOf(':') >= 0 || path.contains("../") || path.equals("..") || path.contains("//"))
            throw new IOException("Unsafe shader bundle path");
        if (!("cache.properties".equals(path) || "warmup_catalog.properties".equals(path)
                || path.startsWith("mesa/") || path.startsWith("dxvk_1.9.2/")
                || path.startsWith("dxvk_2.6.9/")))
            throw new IOException("Unsupported cache entry: " + path);
        for (String part : path.split("/")) if (part.isEmpty() || ".".equals(part) || "..".equals(part))
            throw new IOException("Unsafe shader bundle path");
    }
    private static long checkedAdd(long a, long b) throws IOException {
        if (b < 0 || a > Long.MAX_VALUE - b) throw new IOException("Bundle size overflow");
        return a + b;
    }
    private static String sha256(File file) throws IOException {
        MessageDigest md = digest(); byte[] buffer = new byte[BUFFER];
        try (InputStream in = new BufferedInputStream(new FileInputStream(file), BUFFER)) {
            int n; while ((n = in.read(buffer)) != -1) md.update(buffer, 0, n);
        }
        return hex(md.digest());
    }
    private static MessageDigest digest() throws IOException {
        try { return MessageDigest.getInstance("SHA-256"); }
        catch (Exception e) { throw new IOException("SHA-256 unavailable", e); }
    }
    private static String hex(byte[] bytes) {
        StringBuilder out = new StringBuilder(bytes.length * 2);
        for (byte b : bytes) out.append(String.format(Locale.ROOT, "%02x", b & 0xff));
        return out.toString();
    }
    private static void deleteTree(File file) {
        if (file == null || !file.exists()) return;
        if (java.nio.file.Files.isSymbolicLink(file.toPath())) { file.delete(); return; }
        if (file.isDirectory()) { File[] children = file.listFiles(); if (children != null) for (File child : children) deleteTree(child); }
        file.delete();
    }
    private static final class BoundedInputStream extends InputStream {
        private final InputStream in; private long remaining;
        BoundedInputStream(InputStream in, long max) { this.in = in; remaining = max; }
        @Override public int read() throws IOException {
            if (remaining <= 0) throw new IOException("Bundle manifest is too large");
            int v = in.read(); if (v >= 0) remaining--; return v;
        }
        @Override public int read(byte[] b, int off, int len) throws IOException {
            if (remaining <= 0) throw new IOException("Bundle manifest is too large");
            int n = in.read(b, off, (int)Math.min((long)len, remaining));
            if (n > 0) remaining -= n; return n;
        }
    }
}
