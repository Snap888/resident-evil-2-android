package ch.plum.re2recomp;
import android.net.Uri;
import android.provider.DocumentsContract;
import java.io.File;
import java.io.FileInputStream;
import java.util.Locale;

/** Resolves removable Android storage document IDs to POSIX mount paths. */
final class ExternalGameStorage {
    private ExternalGameStorage() {}
    static String resolveTreePath(Uri tree) {
        if (tree == null || !"com.android.externalstorage.documents".equals(tree.getAuthority())) return null;
        final String id;
        try { id = DocumentsContract.getTreeDocumentId(tree); } catch (Exception e) { return null; }
        if (id == null) return null;
        int colon = id.indexOf(':');
        if (colon <= 0) return null;
        String volume = id.substring(0, colon), relative = id.substring(colon + 1);
        if ("primary".equalsIgnoreCase(volume) || !volume.matches("[A-Za-z0-9_-]{1,64}")) return null;
        String[] parts = relative.replace('\\', '/').split("/");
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
        File exe = find(root, "re2.exe"), pak = find(root, "re_chunk_000.pak");
        if (exe == null || pak == null) return false;
        try (FileInputStream a = new FileInputStream(exe); FileInputStream b = new FileInputStream(pak)) {
            return a.read() >= 0 && b.read() >= 0;
        } catch (Exception e) { return false; }
    }
    private static File find(File dir, String name) {
        File exact = new File(dir, name);
        if (exact.isFile()) return exact;
        File[] files = dir.listFiles();
        if (files == null) return null;
        for (File f : files) if (f.isFile() && f.getName().toLowerCase(Locale.ROOT).equals(name)) return f;
        return null;
    }
}
