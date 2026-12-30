package ch.plum.re2recomp;

import android.net.Uri;
import android.provider.DocumentsContract;

import java.io.File;
import java.io.FileInputStream;
import java.util.Locale;

/** Resolves primary, removable SD and USB OTG SAF trees and validates RE2 installations. */
final class ExternalGameStorage {
    private ExternalGameStorage() {}

    static String resolveTreePath(Uri tree) {
        if (tree == null || !"com.android.externalstorage.documents".equals(tree.getAuthority())) return null;
        final String id;
        try { id = DocumentsContract.getTreeDocumentId(tree); } catch (Exception e) { return null; }
        if (id == null) return null;
        int colon = id.indexOf(':');
        if (colon <= 0) return null;
        String volume = id.substring(0, colon);
        String relative = id.substring(colon + 1);
        final String base;
        if ("primary".equalsIgnoreCase(volume)) {
            base = "/storage/emulated/0";
        } else {
            if (!volume.matches("[A-Za-z0-9_-]{1,64}")) return null;
            base = "/storage/" + volume;
        }
        StringBuilder path = new StringBuilder(base);
        for (String part : relative.replace('\\\\', '/').split("/")) {
            if (part.isEmpty() || ".".equals(part)) continue;
            if ("..".equals(part)) return null;
            path.append('/').append(part);
        }
        return path.toString();
    }

    /** Accept a game root or a nearby parent folder (up to two levels deep). */
    static String findGameRoot(String path) {
        if (path == null) return null;
        return findGameRoot(new File(path), 0);
    }

    private static String findGameRoot(File dir, int depth) {
        if (!dir.isDirectory()) return null;
        if (hasFile(dir, "re2.exe") && hasFile(dir, "re_chunk_000.pak")) return dir.getAbsolutePath();
        if (depth >= 2) return null;
        File[] children = dir.listFiles();
        if (children == null) return null;
        for (File child : children) {
            if (!child.isDirectory() || child.isHidden()) continue;
            String found = findGameRoot(child, depth + 1);
            if (found != null) return found;
        }
        return null;
    }

    static boolean canReadGame(String path) {
        String gameRoot = findGameRoot(path);
        if (gameRoot == null) return false;
        File root = new File(gameRoot);
        File exe = find(root, "re2.exe"), pak = find(root, "re_chunk_000.pak");
        if (exe == null || pak == null) return false;
        try (FileInputStream a = new FileInputStream(exe); FileInputStream b = new FileInputStream(pak)) {
            return a.read() >= 0 && b.read() >= 0;
        } catch (Exception e) { return false; }
    }

    private static boolean hasFile(File dir, String name) { return find(dir, name) != null; }

    private static File find(File dir, String name) {
        File exact = new File(dir, name);
        if (exact.isFile()) return exact;
        File[] files = dir.listFiles();
        if (files == null) return null;
        for (File file : files)
            if (file.isFile() && file.getName().toLowerCase(Locale.ROOT).equals(name)) return file;
        return null;
    }
}
