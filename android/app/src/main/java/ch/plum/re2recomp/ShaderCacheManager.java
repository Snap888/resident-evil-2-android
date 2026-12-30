package ch.plum.re2recomp;

import android.content.Context;
import android.os.Build;

import java.io.File;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.Locale;

/** Persistent graphics-cache layout. Never shares shader caches across presets or driver builds. */
final class ShaderCacheManager {
    static final class Paths {
        final File root, mesa, dxvk192, dxvk269, vulkan;
        Paths(File root) {
            this.root=root;
            mesa=new File(root,"mesa");
            dxvk192=new File(root,"dxvk-1.9.2");
            dxvk269=new File(root,"dxvk-2.6.9");
            vulkan=new File(root,"vulkan");
        }
        void ensure() {
            mesa.mkdirs(); dxvk192.mkdirs(); dxvk269.mkdirs(); vulkan.mkdirs();
        }
    }
    private ShaderCacheManager() {}
    static Paths active(Context c, String preset, String driver) {
        String quality = ("low".equals(preset)||"high".equals(preset)) ? preset : "balanced";
        String identity = (driver == null || driver.isEmpty()) ? "auto" : driver;
        String key = safe(identity) + "-" + digest(Build.FINGERPRINT + "|" + Build.VERSION.SDK_INT + "|" + identity);
        return new Paths(new File(new File(new File(c.getFilesDir(),"shader_cache"),quality),key));
    }
    static File root(Context c) { return new File(c.getFilesDir(),"shader_cache"); }
    static long size(File f) {
        if (f == null || !f.exists()) return 0;
        if (f.isFile()) return f.length();
        File[] a=f.listFiles(); if(a==null)return 0;
        long n=0; for(File x:a)n+=size(x); return n;
    }
    static void delete(File f) {
        if(f==null||!f.exists())return;
        File[] a=f.listFiles(); if(a!=null)for(File x:a)delete(x);
        //noinspection ResultOfMethodCallIgnored
        f.delete();
    }
    static String driverIdentity(Context c, String mode) {
        if (mode != null && mode.startsWith("custom:")) return mode;
        return mode == null ? "auto" : mode;
    }
    private static String safe(String s) {
        String v=s.toLowerCase(Locale.ROOT).replaceAll("[^a-z0-9._-]","_");
        return v.length()>40?v.substring(0,40):v;
    }
    private static String digest(String s) {
        try {
            byte[] b=MessageDigest.getInstance("SHA-256").digest(s.getBytes(StandardCharsets.UTF_8));
            StringBuilder out=new StringBuilder();
            for(int i=0;i<6;i++)out.append(String.format(Locale.ROOT,"%02x",b[i]));
            return out.toString();
        } catch(Exception e) { return "unknown"; }
    }
}
