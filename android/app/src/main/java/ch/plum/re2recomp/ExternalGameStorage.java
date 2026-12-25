package ch.plum.re2recomp;

import android.net.Uri;
import android.provider.DocumentsContract;

import java.io.File;
import java.io.FileInputStream;
import java.util.Locale;

/**
 * Resolves Android's removable-volume document-tree IDs to their mounted POSIX
 * paths. The native Win64 runtime uses open/pread/mmap/opendir, so SAF content
 * URIs cannot be passed to it. MANAGE_EXTERNAL_STORAGE is required for direct
 * POSIX access to the selected removable volume.
 */
final class ExternalGameStorage {
    private ExternalGameStorage() {}

    static String resolveTreePath(Uri tree) {
        if (tree == null || !"com.android.externalstorage.documents".equals(tree.getAuthority())) return null;
        final String id;
        try { id = DocumentsContract.getTreeDocumentId(tree); }
        catch (Exception e) { return null; }
        if (id == null) return null;
        int colon = id.indexOf(':');
        if (colon <= 0) return null;
        String volume = id.substring(0, colon);
        String relative = id.substring(colon + 1);
        if ("primary".equalsIgnoreCase(volume)) return null; // This mode is for removable SD/USB volumes.
        if (!volume.matches("[A-Za-z0-9_-]{1,64}")) return null;
        String[] parts = relative.replace('\\\\', '/').split("/");
        StringBuilder path = new StringBuilder("/storage/").append(volume);
        for (String part : parts) {
            if (part.isEmpty() || ".".equals(part)) continue;
            if ("..".equals(part)) return null;
            path.append('/').append(part);
        }
        return path.toString();
    }

    static boolean canReadGame(String path) {
        if (path == null) return false;
        File root = new File(path);
        File exe = findCaseInsensitive(root, "re2.exe");
        File pak = findCaseInsensitive(root, "re_chunk_000.pak");
        if (exe == null || pak == null || !exe.isFile() || !pak.isFile()) return false;
        try (FileInputStream a = new FileInputStream(exe);
             FileInputStream b = new FileInputStream(pak)) {
            return a.read() >= 0 && b.read() >= 0;
        } catch (Exception e) {
            return false;
        }
    }

    private static File findCaseInsensitive(File dir, String name) {
        File exact = new File(dir, name);
        if (exact.isFile()) return exact;
        File[] files = dir.listFiles();
        if (files == null) return null;
        for (File f : files) if (f.isFile() && f.getName().toLowerCase(Locale.ROOT).equals(name)) return f;
        return null;
    }
}
