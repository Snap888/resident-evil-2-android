package ch.plum.re2recomp;

import android.app.Activity;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Intent;
import android.content.SharedPreferences;
import android.graphics.Color;
import android.graphics.Typeface;
import android.text.SpannableString;
import android.text.Spanned;
import android.text.style.ForegroundColorSpan;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.util.TypedValue;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

/**
 * Start screen for Resident Evil 2 Android: locates or imports PC game data
 * (including removable SD cards via getExternalFilesDirs), manages Vulkan drivers
 * (Auto / Bundled Turnip / System / Custom .zip/.so), saves, presets, and launches the game.
 */
public class Launcher extends Activity {
    private static final int PICK_FOLDER = 1, PICK_PACK = 2, PICK_DRIVER = 3, EXPORT_LOG = 4, PICK_EXTERNAL_GAME = 5, PICK_AOT_CACHE = 6;
    static final String PREFS = "re2recomp";
    static final String PREF_RES = "res_mode";     // 540 | 720 | 900 | 1080 | 1366 | native
    static final String PREF_PRESET = "gfx_preset"; // low | balanced | high
    static final String PREF_FPS = "fps_cap";      // 30 | 60
    static final String PREF_TOUCH = "touch_mode"; // auto | on | off
    static final String PREF_DXVK_ASYNC = "dxvk_async"; // async pipeline compilation toggle
    static final String PREF_DXVK_BACKEND = "dxvk_backend"; // 1.9.2 | 2.6.9
    static final String PREF_TEXTURE_CACHE_MB = "texture_cache_mb"; // 64 | 128 | 256 | 512 | 1024 | 2048
    static final String PREF_FPS_HUD = "fps_hud"; // in-game present-based FPS overlay
    static final String PREF_DXVK_PRESENT_MODE = "dxvk_present_mode"; // auto | mailbox | fifo
    static final String PREF_DXVK_FRAME_LATENCY = "dxvk_frame_latency"; // 1..4 frames; lower latency vs throughput
    static final String PREF_DXVK_SURFACE_TRANSFORM = "dxvk_surface_transform"; // identity default; current is opt-in 2.6.9 WSI A/B
    static final String PREF_WSI_TRACE = "wsi_trace"; // optional Acquire / Fence / QueuePresent timings
    static final String PREF_GPU_PROFILE = "gpu_profile"; // GPU timestamp diagnostics
    static final String PREF_ALL_LOGS = "all_diagnostics"; // one-switch full diagnostic capture
    private static final String PREF_FPS_OPTIMIZATION_MIGRATION = "fps_optimization_migration";
    private static final String PREF_DIAGNOSTIC_MIGRATION = "perf_diagnostic_migration";
    private static final String PREF_EXTERNAL_GAME = "external_game_dir";
    private static final String PREF_EXTERNAL_URI = "external_game_uri";
    private static final String PREF_PENDING_EXTERNAL_URI = "pending_external_game_uri";

    private TextView status, helpView;
    private ProgressBar bar;
    private View play;
    private Button importBtn, packBtn, cancelBtn, importAotBtn;
    private Button presetBtn, resBtn, fpsBtn, touchBtn, drvBtn, importDrvBtn, removeDrvBtn, clearJitBtn, copyLogBtn, exportLogBtn, externalGameBtn, dxvkAsyncBtn, dxvkBackendBtn, textureCacheBtn, perfBtn, fpsHudBtn, presentModeBtn, frameLatencyBtn, surfaceTransformBtn, wsiTraceBtn, gpuProfileBtn, allLogsBtn;
    private android.os.ParcelFileDescriptor packFd;
    private GameImporter importer;
    private final Handler ui = new Handler(Looper.getMainLooper());

    /** All mounted app-specific game directories (internal + removable SD cards). */
    static List<File> allImportDirs(Activity a) {
        List<File> out = new ArrayList<>();
        File[] ext = a.getExternalFilesDirs(null);
        if (ext != null) {
            for (File f : ext) {
                if (f != null && Environment.MEDIA_MOUNTED.equals(Environment.getExternalStorageState(f))) {
                    out.add(new File(f, "game"));
                }
            }
        }
        if (out.isEmpty()) {
            File def = a.getExternalFilesDir(null);
            if (def != null) out.add(new File(def, "game"));
        }
        return out;
    }

    /** All mounted OBB directories (internal + removable SD cards). */
    static List<File> allObbDirs(Activity a) {
        List<File> out = new ArrayList<>();
        File[] obbs = a.getObbDirs();
        if (obbs != null) {
            for (File f : obbs) {
                if (f != null && Environment.MEDIA_MOUNTED.equals(Environment.getExternalStorageState(f))) {
                    out.add(f);
                }
            }
        }
        return out;
    }

    /** Preferred import destination: mounted volume with the most free space (prefers SD card for 23.5 GB PAK). */
    static File bestImportDir(Activity a) {
        List<File> dirs = allImportDirs(a);
        File best = dirs.get(0);
        long bestFree = GameImporter.freeBytes(best);
        for (int i = 1; i < dirs.size(); i++) {
            File cand = dirs.get(i);
            long free = GameImporter.freeBytes(cand);
            if (free > bestFree) { best = cand; bestFree = free; }
        }
        return best;
    }

    static boolean isSdCard(Activity a, File dir) {
        File[] ext = a.getExternalFilesDirs(null);
        if (ext != null && ext.length > 1) {
            String p = dir.getAbsolutePath();
            for (int i = 1; i < ext.length; i++) {
                if (ext[i] != null && p.startsWith(ext[i].getAbsolutePath())) return true;
            }
        }
        return false;
    }

    /** Locates installed game data across internal storage, removable SD card, and OBB dirs. */
    static File gameDir(Activity a) {
        for (File d : allImportDirs(a)) {
            if (GameImporter.installed(d)) return d;
        }
        for (File o : allObbDirs(a)) {
            if (GameImporter.installed(o)) return o;
        }
        return bestImportDir(a);
    }

    /** Private internal save directory, independent of where game data is stored. */
    static File saveDir(Activity a) {
        File target = new File(a.getFilesDir(), "saves");
        if (!target.exists()) target.mkdirs();

        // One-time-compatible migration: preserve existing saves from the old public
        // Android/media location and the historical user/steam_saves fallback.
        migrateSaveFiles(new File(userDir(a), "steam_saves"), target);
        File[] media = a.getExternalMediaDirs();
        if (media != null && media.length > 0 && media[0] != null) {
            migrateSaveFiles(new File(media[0], "saves"), target);
        }
        return target;
    }

    private static void migrateSaveFiles(File source, File target) {
        if (source == null || target == null || !source.isDirectory()
                || source.getAbsolutePath().equals(target.getAbsolutePath())) return;
        File[] entries = source.listFiles();
        if (entries == null) return;
        for (File entry : entries) {
            File dest = new File(target, entry.getName());
            if (entry.isDirectory()) {
                if (dest.isDirectory() || (!dest.exists() && dest.mkdirs())) {
                    migrateSaveFiles(entry, dest);
                }
            } else if (entry.isFile() && !dest.exists()) { // Never overwrite a newer internal save.
                File parent = dest.getParentFile();
                if (parent != null) parent.mkdirs();
                try (FileInputStream in = new FileInputStream(entry);
                     java.io.FileOutputStream out = new java.io.FileOutputStream(dest)) {
                    byte[] buffer = new byte[64 * 1024];
                    int count;
                    while ((count = in.read(buffer)) != -1) out.write(buffer, 0, count);
                    out.getFD().sync();
                } catch (Exception e) {
                    // Leave the original untouched; a later launch can retry the copy.
                    dest.delete();
                }
            }
        }
    }

    static File userDir(Activity a) { return new File(a.getExternalFilesDir(null), "user"); }
    static File jitCacheDir(Activity a) { return new File(userDir(a), "jit_cache"); }

    private int dp(int v) { return (int) TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v, getResources().getDisplayMetrics()); }


    private GradientDrawable rounded(int color, int stroke, int radius) {
        GradientDrawable d = new GradientDrawable();
        d.setColor(color);
        d.setCornerRadius(dp(radius));
        if (stroke != 0) d.setStroke(dp(1), stroke);
        return d;
    }

    private void styleButton(Button b, boolean primary) {
        b.setAllCaps(false);
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, primary ? 19 : 12);
        b.setTypeface(Typeface.DEFAULT, primary ? Typeface.BOLD : Typeface.NORMAL);
        b.setTextColor(Color.WHITE);
        b.setMinHeight(dp(primary ? 82 : 46));
        b.setPadding(dp(10), dp(7), dp(10), dp(7));
        b.setBackground(rounded(primary ? Color.argb(174,196,30,58) : Color.argb(28,18,20,25),
                primary ? Color.argb(210,226,62,84) : Color.argb(78,220,224,232), primary ? 14 : 12));
        b.setElevation(dp(primary ? 7 : 2));
    }

    private TextView sectionLabel(String value) {
        TextView t = new TextView(this);
        t.setText(value);
        t.setTextColor(Color.rgb(244,241,240));
        t.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        t.setTypeface(Typeface.DEFAULT_BOLD);
        t.setPadding(0, 0, 0, dp(10));
        return t;
    }

    private void styleTab(Button tab, boolean selected) {
        tab.setAllCaps(false);
        tab.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
        tab.setTypeface(Typeface.DEFAULT, selected ? Typeface.BOLD : Typeface.NORMAL);
        tab.setTextColor(Color.WHITE);
        tab.setMinHeight(dp(38));
        tab.setPadding(dp(5), dp(4), dp(5), dp(4));
        tab.setBackground(rounded(selected ? Color.argb(150,132,25,36) : Color.argb(22,18,20,25),
                selected ? Color.argb(205,235,75,88) : Color.argb(65,220,224,232), 10));
    }

    private void styleMenuButton(Button button, boolean selected) {
        button.setAllCaps(false);
        button.setGravity(android.view.Gravity.CENTER_VERTICAL | android.view.Gravity.LEFT);
        button.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        button.setTypeface(Typeface.DEFAULT, Typeface.BOLD);
        button.setTextColor(Color.WHITE);
        button.setPadding(dp(16), dp(8), dp(10), dp(8));
        button.setMinHeight(dp(46));
        button.setBackground(rounded(selected ? Color.argb(142,196,25,43) : Color.argb(12,255,255,255),
                selected ? Color.argb(220,255,72,88) : Color.argb(42,235,238,245), 3));
    }

    private void showMenuPage(int selected, LinearLayout[] pages, Button[] buttons) {
        for (int i = 0; i < pages.length; i++) {
            pages[i].setVisibility(i == selected ? View.VISIBLE : View.GONE);
            styleMenuButton(buttons[i], i == selected);
        }
    }

    private void showSettingsPage(int selected, LinearLayout[] pages, Button[] tabs) {
        for (int i = 0; i < pages.length; i++) {
            pages[i].setVisibility(i == selected ? View.VISIBLE : View.GONE);
            styleTab(tabs[i], i == selected);
        }
    }

    private LinearLayout card() {
        LinearLayout c = new LinearLayout(this);
        c.setOrientation(LinearLayout.VERTICAL);
        c.setPadding(dp(14), dp(12), dp(14), dp(12));
        c.setBackground(rounded(Color.argb(112, 13,15,19), Color.argb(112,190,196,208), 16));
        c.setElevation(dp(3));
        return c;
    }

    private LinearLayout horizontalRow() {
        LinearLayout r = new LinearLayout(this);
        r.setOrientation(LinearLayout.HORIZONTAL);
        r.setGravity(android.view.Gravity.CENTER_VERTICAL);
        return r;
    }

    private void addGap(LinearLayout parent, int height) {
        View gap = new View(this);
        parent.addView(gap, new LinearLayout.LayoutParams(1, dp(height)));
    }

    private static long dirSize(File f) {
        if (f == null || !f.exists()) return 0L;
        if (f.isFile()) return f.length();
        File[] list = f.listFiles();
        if (list == null) return 0L;
        long s = 0L;
        for (File c : list) s += dirSize(c);
        return s;
    }

    private static void deleteRecursive(File f) {
        if (f == null || !f.exists()) return;
        File[] list = f.listFiles();
        if (list != null) for (File c : list) deleteRecursive(c);
        f.delete();
    }

    private String driverLabel(SharedPreferences p) {
        String mode = p.getString(VulkanDriverManager.PREF_DRIVER_MODE, "auto");
        if ("turnip".equals(mode)) return getString(R.string.drv_turnip);
        if ("system".equals(mode)) return getString(R.string.drv_system);
        VulkanDriverManager.CustomDriver cd = VulkanDriverManager.findSelected(this, p);
        if (cd != null) return getString(R.string.drv_custom, cd.name);
        return getString(R.string.drv_auto);
    }

    private boolean isLowRamDevice() {
        android.app.ActivityManager am = (android.app.ActivityManager) getSystemService(ACTIVITY_SERVICE);
        if (am == null) return false;
        android.app.ActivityManager.MemoryInfo mi = new android.app.ActivityManager.MemoryInfo();
        am.getMemoryInfo(mi);
        return mi.totalMem > 0L && mi.totalMem <= (9L << 30);
    }

    private String defaultPreset() { return "balanced"; }
    private int defaultFps() { return isLowRamDevice() ? 30 : 60; }
    private String defaultRes() {
        if (!isLowRamDevice()) return "720";
        android.util.DisplayMetrics dm = new android.util.DisplayMetrics();
        getWindowManager().getDefaultDisplay().getRealMetrics(dm);
        int maxDim = Math.max(dm.widthPixels, dm.heightPixels);
        if (maxDim >= 2400) return "1080";
        if (maxDim >= 1600) return "900";
        return "720";
    }

    private void updateSettingButtons() {
        SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);

        String preset = p.getString(PREF_PRESET, defaultPreset());
        int pStr = R.string.preset_low;
        if ("balanced".equals(preset)) pStr = R.string.preset_balanced;
        else if ("high".equals(preset)) pStr = R.string.preset_high;
        presetBtn.setText(getString(R.string.setting_preset, getString(pStr)));

        String res = p.getString(PREF_RES, defaultRes());
        int resStr = R.string.res_720p;
        if ("540".equals(res)) resStr = R.string.res_540p;
        else if ("900".equals(res)) resStr = R.string.res_900p;
        else if ("1080".equals(res)) resStr = R.string.res_1080p;
        else if ("1366".equals(res)) resStr = R.string.res_1366p;
        else if ("native".equals(res)) resStr = R.string.res_native;
        resBtn.setText(getString(R.string.setting_res, getString(resStr)));

        int fps = p.getInt(PREF_FPS, defaultFps());
        fpsBtn.setText(getString(R.string.setting_fps, getString(fps == 30 ? R.string.fps_30 : R.string.fps_60)));

        String touch = p.getString(PREF_TOUCH, "auto");
        int tStr = R.string.touch_auto;
        if ("on".equals(touch)) tStr = R.string.touch_on;
        else if ("off".equals(touch)) tStr = R.string.touch_off;
        touchBtn.setText(getString(R.string.setting_touch, getString(tStr)));

        drvBtn.setText(getString(R.string.setting_driver, driverLabel(p)));
        fpsHudBtn.setText(getString(R.string.setting_fps_hud,
                getString(p.getBoolean(PREF_FPS_HUD, false) ? R.string.fps_hud_on : R.string.fps_hud_off)));
        dxvkAsyncBtn.setText(getString(R.string.setting_dxvk_async,
                getString(p.getBoolean(PREF_DXVK_ASYNC, true) ? R.string.dxvk_async_on : R.string.dxvk_async_off)));
        String dxvkBackend = p.getString(PREF_DXVK_BACKEND, "1.9.2");
        dxvkBackendBtn.setText(getString(R.string.setting_dxvk_backend,
                getString("2.6.9".equals(dxvkBackend) ? R.string.dxvk_backend_269 : R.string.dxvk_backend_192)));
        int textureCacheMb = p.getInt(PREF_TEXTURE_CACHE_MB, 256);
        if (textureCacheMb != 64 && textureCacheMb != 128 && textureCacheMb != 256 && textureCacheMb != 512 && textureCacheMb != 1024 && textureCacheMb != 2048) textureCacheMb = 256;
        textureCacheBtn.setText(getString(R.string.setting_texture_cache, textureCacheMb));
        String presentMode = p.getString(PREF_DXVK_PRESENT_MODE, "auto");
        int presentModeLabel = "fifo".equals(presentMode) ? R.string.present_mode_fifo
                : "mailbox".equals(presentMode) ? R.string.present_mode_mailbox : R.string.present_mode_auto;
        presentModeBtn.setText(getString(R.string.setting_present_mode, getString(presentModeLabel)));
        int frameLatency = Math.max(1, Math.min(4, p.getInt(PREF_DXVK_FRAME_LATENCY, 2)));
        int frameLatencyLabel = frameLatency == 1 ? R.string.frame_latency_1
                : frameLatency == 3 ? R.string.frame_latency_3 : frameLatency == 4 ? R.string.frame_latency_4 : R.string.frame_latency_2;
        frameLatencyBtn.setText(getString(R.string.setting_frame_latency, getString(frameLatencyLabel)));
        /* Current-transform pre-rotation is not safe until the presenter also
         * rotates swapchain extent and image/viewport mapping. Keep the UI on
         * the verified identity path rather than exposing a non-functional A/B. */
        surfaceTransformBtn.setText(getString(R.string.setting_surface_transform,
                getString(R.string.surface_transform_identity)));
        surfaceTransformBtn.setEnabled(false);
        wsiTraceBtn.setText(getString(R.string.setting_wsi_trace,
                getString(p.getBoolean(PREF_WSI_TRACE, false) ? R.string.wsi_trace_on : R.string.wsi_trace_off)));
        gpuProfileBtn.setText(getString(R.string.setting_gpu_profile,
                getString(p.getBoolean(PREF_GPU_PROFILE, false) ? R.string.gpu_profile_on : R.string.gpu_profile_off)));
        gpuProfileBtn.setEnabled("2.6.9".equals(dxvkBackend));
        allLogsBtn.setText(getString(R.string.setting_all_logs,
                getString(p.getBoolean(PREF_ALL_LOGS, false) ? R.string.all_logs_on : R.string.all_logs_off)));
        VulkanDriverManager.CustomDriver selCustom = VulkanDriverManager.findSelected(this, p);
        removeDrvBtn.setVisibility(selCustom != null ? View.VISIBLE : View.GONE);
    }

    private void applyPerformanceProfile() {
        SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
        p.edit()
                .putString(PREF_RES, "720")
                .putString(PREF_PRESET, "balanced")
                .putInt(PREF_FPS, 60)
                .putBoolean(PREF_DXVK_ASYNC, true)
                .putString(PREF_DXVK_BACKEND, "1.9.2")
                .putString(PREF_DXVK_PRESENT_MODE, "fifo")
                .putInt(PREF_DXVK_FRAME_LATENCY, 2)
                .putBoolean(PREF_WSI_TRACE, false)
                .putBoolean(PREF_GPU_PROFILE, false)
                .putBoolean(PREF_ALL_LOGS, false)
                .apply();
        updateSettingButtons();
        status.setText(R.string.status_performance_applied);
    }

    private void cycleDriver() {
        SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
        List<String> modes = new ArrayList<>();
        modes.add("auto");
        modes.add("turnip");
        modes.add("system");
        for (VulkanDriverManager.CustomDriver d : VulkanDriverManager.list(this)) {
            modes.add("custom:" + d.id);
        }
        String cur = p.getString(VulkanDriverManager.PREF_DRIVER_MODE, "auto");
        int idx = modes.indexOf(cur);
        String next = modes.get((idx + 1) % modes.size());
        p.edit().putString(VulkanDriverManager.PREF_DRIVER_MODE, next).apply();
        updateSettingButtons();
    }

    private void updateJitCacheButton() {
        if (clearJitBtn == null) return;
        File u = userDir(this);
        long bytes = dirSize(jitCacheDir(this))
                + dirSize(new File(u, "dxvk_cache"))
                + dirSize(new File(u, "dxvk269_cache"))
                + dirSize(new File(u, "pak_disk_cache"))
                + dirSize(new File(u, "mesa_cache"))
                + dirSize(new File(u, "texture_cache"))
                + dirSize(new File(u, "vk_pipeline_cache"))
                + dirSize(new File(getCacheDir(), "mesa_cache"))
                + dirSize(new File(getCacheDir(), "texture_cache"))
                + dirSize(new File(u, "app_process64.dxvk-cache"))
                + dirSize(new File(u, "vk_pipeline.cache"));
        String sz = bytes <= 0L
                ? getString(R.string.status_jit_cache_empty)
                : (bytes >= (1024L * 1024L * 1024L)
                    ? String.format(Locale.ROOT, "%.2f GB", bytes / (1024.0 * 1024.0 * 1024.0))
                    : String.format(Locale.ROOT, "%.1f MB", bytes / (1024.0 * 1024.0)));
        clearJitBtn.setText(getString(R.string.btn_clear_jit_cache, sz));
        clearJitBtn.setEnabled(bytes > 0L);
    }

    private String readSmallFile(File f) {
        if (!f.isFile()) return "";
        try (FileInputStream fis = new FileInputStream(f)) {
            byte[] b = new byte[(int) Math.min(f.length(), 4096)];
            int n = fis.read(b);
            return n > 0 ? new String(b, 0, n, StandardCharsets.UTF_8).trim() : "";
        } catch (Exception e) {
            return "";
        }
    }

    private void appendDiagnosticHeader(StringBuilder sb) {
        SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
        sb.append("=== Resident Evil 2 Android Diagnostic Header ===\n");
        boolean hasAot = Re2Activity.hasBundledAot(this);
        sb.append("App: v").append(BuildConfig.VERSION_NAME)
          .append(" (code ").append(BuildConfig.VERSION_CODE)
          .append(hasAot ? ", ARM64 AOT + Lazy JIT re2jit-v4" : (BuildConfig.LAZY_JIT ? ", Lazy JIT re2jit-v4" : ", AOT")).append(")\n");
        sb.append("Device: ").append(Build.MANUFACTURER).append(' ').append(Build.MODEL)
          .append(" (Android ").append(Build.VERSION.RELEASE).append(" / API ").append(Build.VERSION.SDK_INT);
        if (Build.VERSION.SDK_INT >= 31 && Build.SOC_MODEL != null && !Build.SOC_MODEL.isEmpty()) {
            sb.append(" / SoC ").append(Build.SOC_MODEL);
        }
        sb.append(")\n");
        sb.append("Launcher Settings: res=").append(p.getString(PREF_RES, defaultRes()))
          .append(" preset=").append(p.getString(PREF_PRESET, defaultPreset()))
          .append(" fps=").append(p.getInt(PREF_FPS, defaultFps()))
          .append(" driver=").append(p.getString(VulkanDriverManager.PREF_DRIVER_MODE, "auto"))
          .append(" touch=").append(p.getString(PREF_TOUCH, "auto"))
          .append(" dxvk=").append(p.getString(PREF_DXVK_BACKEND, "1.9.2"))
          .append(" texture_cache_mb=").append(p.getInt(PREF_TEXTURE_CACHE_MB, 256))
          .append(" present=").append(p.getString(PREF_DXVK_PRESENT_MODE, "auto"))
          .append(" wsi_trace=").append(p.getBoolean(PREF_WSI_TRACE, false))
          .append(" gpu_timestamps=").append(p.getBoolean(PREF_GPU_PROFILE, false)).append('\n');
        VulkanDriverManager.CustomDriver cd = VulkanDriverManager.findSelected(this, p);
        if (cd != null) {
            sb.append("Custom Vulkan Driver: ").append(cd.name).append(" (").append(cd.dirPath).append('/').append(cd.libName).append(")\n");
        }
        String lastDiag = readSmallFile(new File(userDir(this), "last_diag.txt"));
        if (!lastDiag.isEmpty()) {
            sb.append(lastDiag).append('\n');
        } else {
            String gpuModel = readSmallFile(new File("/sys/class/kgsl/kgsl-3d0/gpu_model"));
            if (!gpuModel.isEmpty()) sb.append("GPU: ").append(gpuModel).append('\n');
        }
        sb.append("GameDir: ").append(gameDir(this).getAbsolutePath()).append('\n');
        sb.append("=================================================\n");
    }

    private void appendTailFiltered(StringBuilder sb, File f, long maxBytes, String tag) {
        if (!f.isFile()) { sb.append("(not present)\n"); return; }
        long len = f.length();
        if (len <= 0L) { sb.append("(empty)\n"); return; }
        try (java.io.RandomAccessFile raf = new java.io.RandomAccessFile(f, "r")) {
            int cap = (int) Math.min(len, maxBytes);
            if (len > cap) {
                raf.seek(len - cap);
                sb.append("[").append(tag).append("] truncated first ").append((len - cap) / 1024L).append(" KB of ").append(f.getName()).append('\n');
            }
            byte[] buf = new byte[cap];
            raf.readFully(buf);
            String text = new String(buf, StandardCharsets.UTF_8);
            String[] lines = text.split("\n");
            int start = len > cap && lines.length > 1 ? 1 : 0;
            int suppressed = 0;
            for (int i = start; i < lines.length; i++) {
                String line = lines[i];
                /* Collapse repetitive teardown/DXGI query spam so real errors stay visible */
                if (line.contains("Unknown interface query") || line.contains("DeleteCriticalSection")
                        || line.contains("VirtualFree") || line.startsWith("warn:  hp: fence sync")) {
                    suppressed++;
                    continue;
                }
                sb.append(line).append('\n');
            }
            if (suppressed > 0) sb.append("[").append(tag).append("] filtered ").append(suppressed).append(" noisy lines\n");
        } catch (Exception e) {
            sb.append("[").append(tag).append("] read error (").append(f.getName()).append("): ").append(e.getMessage()).append('\n');
        }
    }

    private void copyRuntimeLog() {
        StringBuilder sb = new StringBuilder();
        appendDiagnosticHeader(sb);
        File logFile = new File(userDir(this), "runtime.log");
        boolean hasLog = logFile.isFile() && logFile.length() > 0L;
        if (hasLog) {
            appendTailFiltered(sb, logFile, 256L * 1024L, "copy-log");
        }
        File errFile = new File(userDir(this), "stderr.log");
        if (errFile.isFile() && errFile.length() > 0L) {
            String errTail = readSmallFile(errFile);
            if (!errTail.isEmpty()) {
                sb.append("\n--- stderr / JIT ---\n").append(errTail).append('\n');
            }
        }
        String out = sb.toString();
        ClipboardManager cm = (ClipboardManager) getSystemService(CLIPBOARD_SERVICE);
        if (cm != null) {
            cm.setPrimaryClip(ClipData.newPlainText("re2-runtime.log", out));
            if (hasLog) status.setText(getString(R.string.status_log_copied, Math.max(1, out.length() / 1024)));
            else status.setText(R.string.status_log_empty);
        }
    }

    private String buildExportLog() {
        StringBuilder sb = new StringBuilder(65536);
        appendDiagnosticHeader(sb);
        File u = userDir(this);
        sb.append("\n=== runtime.log ===\n");
        appendTailFiltered(sb, new File(u, "runtime.log"), 2L * 1024L * 1024L, "export-log");

        File errFile = new File(u, "stderr.log");
        if (errFile.isFile() && errFile.length() > 0L) {
            sb.append("\n=== stderr.log ===\n");
            appendTailFiltered(sb, errFile, 512L * 1024L, "export-log");
        }

        File[] extras = u.listFiles((dir, name) -> {
            String lo = name.toLowerCase(Locale.US);
            return lo.startsWith("crash") || lo.startsWith("stopdump") || lo.startsWith("port-last-trap")
                    || lo.endsWith("_d3d11.log") || lo.endsWith(".dmp.txt");
        });
        if (extras != null && extras.length > 0) {
            java.util.Arrays.sort(extras, (a, b) -> Long.compare(b.lastModified(), a.lastModified()));
            int count = Math.min(extras.length, 4);
            for (int i = 0; i < count; i++) {
                if (!extras[i].isFile() || extras[i].length() <= 0L) continue;
                sb.append("\n=== ").append(extras[i].getName()).append(" ===\n");
                appendTailFiltered(sb, extras[i], 256L * 1024L, "export-log");
            }
        }

        sb.append("\n=== logcat (recent process lines) ===\n");
        try {
            Process proc = new ProcessBuilder("logcat", "-d", "-t", "200", "--pid=" + android.os.Process.myPid())
                    .redirectErrorStream(true).start();
            try (BufferedReader br = new BufferedReader(new InputStreamReader(proc.getInputStream(), StandardCharsets.UTF_8))) {
                String line;
                int totalChars = 0;
                while ((line = br.readLine()) != null && totalChars < 65536) {
                    sb.append(line).append('\n');
                    totalChars += line.length() + 1;
                }
            }
            proc.destroy();
        } catch (Exception e) {
            sb.append("(logcat unavailable: ").append(e.getMessage()).append(")\n");
        }
        return sb.toString();
    }

    private void exportRuntimeLog() {
        String ts = new java.text.SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(new java.util.Date());
        Intent i = new Intent(Intent.ACTION_CREATE_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("text/plain");
        i.putExtra(Intent.EXTRA_TITLE, "re2-log-" + ts + ".txt");
        try {
            startActivityForResult(i, EXPORT_LOG);
        } catch (Exception e) {
            status.setText(getString(R.string.status_log_export_failed, String.valueOf(e.getMessage())));
        }
    }

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        applyImmersiveMode();
        if (!isTaskRoot() && Intent.ACTION_MAIN.equals(getIntent().getAction())
                && getIntent().hasCategory(Intent.CATEGORY_LAUNCHER)) {
            finish();
            return;
        }
        SharedPreferences startupPrefs = getSharedPreferences(PREFS, MODE_PRIVATE);
        if (startupPrefs.getInt(PREF_FPS_OPTIMIZATION_MIGRATION, 0) < 1) {
            SharedPreferences.Editor optimize = startupPrefs.edit()
                    .putString(PREF_DXVK_PRESENT_MODE, "fifo")
                    .putInt(PREF_DXVK_FRAME_LATENCY, 2)
                    .putBoolean(PREF_WSI_TRACE, false)
                    .putBoolean(PREF_GPU_PROFILE, false)
                    .putBoolean(PREF_DXVK_ASYNC, true);
            /* This device was running native/high at 10-20 FPS. Move that exact
             * configuration to the existing 720p/Balanced mobile performance profile once.
             * The user remains free to raise quality again from the launcher. */
            if ("native".equals(startupPrefs.getString(PREF_RES, "native"))
                    && "high".equals(startupPrefs.getString(PREF_PRESET, "high"))) {
                optimize.putString(PREF_RES, "720").putString(PREF_PRESET, "balanced");
            }
            optimize.putInt(PREF_FPS_OPTIMIZATION_MIGRATION, 1).apply();
        }
        /* Clear old diagnostic toggles once. They add CPU/driver work and are
         * no longer enabled for everyday gameplay; users can still opt in. */
        if (startupPrefs.getInt(PREF_DIAGNOSTIC_MIGRATION, 0) < 1) {
            startupPrefs.edit()
                    .putBoolean(PREF_WSI_TRACE, false)
                    .putBoolean(PREF_GPU_PROFILE, false)
                    .putInt(PREF_DIAGNOSTIC_MIGRATION, 1)
                    .apply();
        }
        for (File d : allImportDirs(this)) d.mkdirs();
        userDir(this).mkdirs();
        saveDir(this);

        final int bg = Color.TRANSPARENT;
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setPadding(dp(14), dp(10), dp(14), dp(8));
        root.setBackgroundColor(bg);

        final ScrollView settingsScroll = new ScrollView(this);
        settingsScroll.setFillViewport(false);
        settingsScroll.setClipToPadding(false);

        LinearLayout main = new LinearLayout(this);
        main.setOrientation(LinearLayout.HORIZONTAL);
        main.setGravity(android.view.Gravity.FILL);
        root.addView(main, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));

        // LEFT: primary launch and data actions.
        LinearLayout left = new LinearLayout(this);
        left.setOrientation(LinearLayout.VERTICAL);
        left.setPadding(dp(14), dp(12), dp(14), dp(12));
        left.setBackground(rounded(Color.argb(112, 8,10,14), Color.argb(105,150,155,166), 18));
        ScrollView leftScroll = new ScrollView(this);
        leftScroll.setFillViewport(true);
        leftScroll.setVerticalScrollBarEnabled(false);
        leftScroll.addView(left);
        main.addView(leftScroll, new LinearLayout.LayoutParams(0,
                ViewGroup.LayoutParams.MATCH_PARENT, 0.37f));

        TextView title = new TextView(this);
        SpannableString logoText = new SpannableString("RESIDENT EVIL 2");
        logoText.setSpan(new ForegroundColorSpan(Color.rgb(190, 34, 45)),
                9, 10, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        title.setText(logoText);
        title.setTextColor(Color.rgb(244,241,240));
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 27);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        left.addView(title);

        TextView subtitle = new TextView(this);
        subtitle.setText(getString((!BuildConfig.LAZY_JIT || Re2Activity.hasBundledAot(this))
                ? R.string.subtitle_aot : R.string.subtitle_lazy, BuildConfig.VERSION_NAME));
        subtitle.setTextColor(Color.rgb(151,151,158));
        subtitle.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
        subtitle.setPadding(0, 0, 0, dp(10));
        left.addView(subtitle);

        status = new TextView(this);
        status.setTextColor(Color.rgb(185,185,192));
        status.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
        status.setMaxLines(2);
        status.setEllipsize(android.text.TextUtils.TruncateAt.END);
        left.addView(status, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(38)));

        bar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        bar.setMax(1000);
        bar.setVisibility(View.GONE);
        left.addView(bar, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(7)));

        FrameLayout playCard = new FrameLayout(this);
        playCard.setBackground(rounded(Color.argb(150, 72, 9, 18), Color.argb(130,190,42,56), 0));
        playCard.setClipToOutline(true);
        playCard.setClickable(true);
        playCard.setFocusable(true);
        playCard.setContentDescription(getString(R.string.btn_play));
        ImageView playCover = new ImageView(this);
        playCover.setImageResource(R.drawable.re2_background);
        playCover.setScaleType(ImageView.ScaleType.CENTER_CROP);
        playCard.addView(playCover, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        View playShade = new View(this);
        playShade.setBackgroundColor(0x55000000);
        playCard.addView(playShade, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        TextView playLabel = new TextView(this);
        playLabel.setText(R.string.btn_play);
        playLabel.setTextColor(Color.WHITE);
        playLabel.setTextSize(TypedValue.COMPLEX_UNIT_SP, 34);
        playLabel.setTypeface(Typeface.create("sans-serif-black", Typeface.BOLD));
        playLabel.setGravity(android.view.Gravity.CENTER);
        playLabel.setShadowLayer(dp(5), 0, dp(2), Color.BLACK);
        playCard.addView(playLabel, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        playCard.setOnClickListener(v -> startGame());
        play = playCard;
        LinearLayout.LayoutParams playLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(82));
        playLp.topMargin = dp(10);
        playLp.bottomMargin = dp(10);
        left.addView(playCard, playLp);

        // LEFT: game launch plus the five primary menu destinations.
        LinearLayout nav = new LinearLayout(this);
        nav.setOrientation(LinearLayout.VERTICAL);
        nav.setPadding(0, dp(5), 0, 0);
        Button dataNav = new Button(this);
        Button optionsNav = new Button(this);
        Button vulkanNav = new Button(this);
        Button controlsNav = new Button(this);
        Button supportNav = new Button(this);
        Button[] menuButtons = new Button[] { dataNav, optionsNav, vulkanNav, controlsNav, supportNav };
        int[] menuLabels = new int[] {
                R.string.ui_group_game_data, R.string.ui_group_graphics,
                R.string.ui_group_vulkan, R.string.ui_group_controls,
                R.string.ui_group_support
        };
        for (int i = 0; i < menuButtons.length; i++) {
            final int pageIndex = i;
            Button item = menuButtons[i];
            item.setText(menuLabels[i]);
            styleMenuButton(item, i == 0);
            LinearLayout.LayoutParams itemLp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, dp(48));
            if (i > 0) itemLp.topMargin = dp(5);
            nav.addView(item, itemLp);
        }
        left.addView(nav);

        // RIGHT: one content page per left-menu group. No second tab strip.
        LinearLayout settings = new LinearLayout(this);
        settings.setOrientation(LinearLayout.VERTICAL);
        settings.setPadding(dp(12), 0, 0, dp(4));
        settingsScroll.addView(settings);

        LinearLayout dataPage = new LinearLayout(this);
        dataPage.setOrientation(LinearLayout.VERTICAL);
        LinearLayout graphicsPage = new LinearLayout(this);
        graphicsPage.setOrientation(LinearLayout.VERTICAL);
        LinearLayout vulkanDxvkPage = new LinearLayout(this);
        vulkanDxvkPage.setOrientation(LinearLayout.VERTICAL);
        LinearLayout controlsPage = new LinearLayout(this);
        controlsPage.setOrientation(LinearLayout.VERTICAL);
        LinearLayout supportPage = new LinearLayout(this);
        supportPage.setOrientation(LinearLayout.VERTICAL);

        LinearLayout[] pages = new LinearLayout[] {
                dataPage, graphicsPage, vulkanDxvkPage, controlsPage, supportPage
        };
        settings.addView(dataPage);
        settings.addView(graphicsPage);
        settings.addView(vulkanDxvkPage);
        settings.addView(controlsPage);
        settings.addView(supportPage);

        LinearLayout rightPanel = new LinearLayout(this);
        rightPanel.setOrientation(LinearLayout.VERTICAL);
        rightPanel.addView(settingsScroll, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));
        LinearLayout.LayoutParams rightLp = new LinearLayout.LayoutParams(0,
                ViewGroup.LayoutParams.MATCH_PARENT, 0.63f);
        rightLp.leftMargin = dp(8);
        main.addView(rightPanel, rightLp);
        showMenuPage(0, pages, menuButtons);
        for (int i = 0; i < menuButtons.length; i++) {
            final int pageIndex = i;
            menuButtons[i].setOnClickListener(v -> {
                showMenuPage(pageIndex, pages, menuButtons);
                settingsScroll.scrollTo(0, 0);
            });
        }

        dataPage.addView(sectionLabel(getString(R.string.ui_group_game_data)));
        LinearLayout dataCard = card();
        dataCard.addView(sectionLabel(getString(R.string.ui_group_game_data)));
        TextView dataDescription = new TextView(this);
        dataDescription.setText(R.string.ui_game_data_description);
        dataDescription.setTextColor(Color.rgb(175,175,182));
        dataDescription.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        dataDescription.setPadding(0, 0, 0, dp(10));
        dataCard.addView(dataDescription);
        LinearLayout importRow = horizontalRow();
        importBtn = new Button(this);
        importBtn.setText(R.string.btn_import_folder);
        styleButton(importBtn, false);
        importBtn.setOnClickListener(v -> pickFolder());
        packBtn = new Button(this);
        packBtn.setText(R.string.btn_import_pack);
        styleButton(packBtn, false);
        packBtn.setOnClickListener(v -> pickPack());
        LinearLayout.LayoutParams half = new LinearLayout.LayoutParams(0, dp(52), 1f);
        half.rightMargin = dp(5);
        importRow.addView(importBtn, half);
        LinearLayout.LayoutParams half2 = new LinearLayout.LayoutParams(0, dp(52), 1f);
        half2.leftMargin = dp(5);
        importRow.addView(packBtn, half2);
        dataCard.addView(importRow);

        cancelBtn = new Button(this);
        cancelBtn.setText(R.string.btn_cancel);
        styleButton(cancelBtn, false);
        cancelBtn.setVisibility(View.GONE);
        cancelBtn.setOnClickListener(v -> { if (importer != null) importer.cancel(); });
        LinearLayout.LayoutParams cancelLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(44));
        cancelLp.topMargin = dp(7);
        dataCard.addView(cancelBtn, cancelLp);

        externalGameBtn = new Button(this);
        externalGameBtn.setText(R.string.btn_run_external);
        styleButton(externalGameBtn, false);
        externalGameBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        externalGameBtn.setOnClickListener(v -> pickExternalGameFolder());
        externalGameBtn.setOnLongClickListener(v -> {
            getSharedPreferences(PREFS, MODE_PRIVATE).edit()
                    .remove(PREF_EXTERNAL_GAME).remove(PREF_EXTERNAL_URI)
                    .remove(PREF_PENDING_EXTERNAL_URI).apply();
            externalGameBtn.setText(R.string.btn_run_external);
            refresh();
            return true;
        });
        LinearLayout.LayoutParams extLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(52));
        extLp.topMargin = dp(8);
        dataCard.addView(externalGameBtn, extLp);
        dataPage.addView(dataCard);

        graphicsPage.addView(sectionLabel(getString(R.string.ui_group_graphics)));
        LinearLayout graphics = card();
        graphics.addView(sectionLabel(getString(R.string.ui_graphics_title)));
        LinearLayout graphicsRow = horizontalRow();
        presetBtn = new Button(this);
        presetBtn.setOnClickListener(v -> {
            SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
            String cur = p.getString(PREF_PRESET, defaultPreset());
            String next = "low".equals(cur) ? "balanced" : "balanced".equals(cur) ? "high" : "low";
            p.edit().putString(PREF_PRESET, next).apply();
            updateSettingButtons();
        });
        resBtn = new Button(this);
        resBtn.setOnClickListener(v -> {
            SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
            String cur = p.getString(PREF_RES, defaultRes());
            String next = "720".equals(cur) ? "900" : "900".equals(cur) ? "1080"
                    : "1080".equals(cur) ? "1366" : "1366".equals(cur) ? "native"
                    : "native".equals(cur) ? "540" : "720";
            p.edit().putString(PREF_RES, next).apply();
            updateSettingButtons();
        });
        fpsBtn = new Button(this);
        fpsBtn.setOnClickListener(v -> {
            SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
            p.edit().putInt(PREF_FPS, p.getInt(PREF_FPS, defaultFps()) == 60 ? 30 : 60).apply();
            updateSettingButtons();
        });
        styleButton(presetBtn, false); styleButton(resBtn, false); styleButton(fpsBtn, false);
        LinearLayout.LayoutParams settingWeight = new LinearLayout.LayoutParams(0, dp(54), 1f);
        settingWeight.rightMargin = dp(5);
        graphicsRow.addView(presetBtn, settingWeight);
        LinearLayout.LayoutParams settingWeight2 = new LinearLayout.LayoutParams(0, dp(54), 1f);
        settingWeight2.leftMargin = dp(3); settingWeight2.rightMargin = dp(3);
        graphicsRow.addView(resBtn, settingWeight2);
        LinearLayout.LayoutParams settingWeight3 = new LinearLayout.LayoutParams(0, dp(54), 1f);
        settingWeight3.leftMargin = dp(5);
        graphicsRow.addView(fpsBtn, settingWeight3);
        graphics.addView(graphicsRow);
        perfBtn = new Button(this);
        perfBtn.setText(R.string.btn_performance_profile);
        styleButton(perfBtn, false);
        perfBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        perfBtn.setOnClickListener(v -> applyPerformanceProfile());
        LinearLayout.LayoutParams full = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(44));
        full.topMargin = dp(8);
        graphics.addView(perfBtn, full);
        graphicsPage.addView(graphics);

        vulkanDxvkPage.addView(sectionLabel(getString(R.string.ui_group_vulkan)));
        LinearLayout driver = card();
        driver.addView(sectionLabel(getString(R.string.ui_driver_title)));
        LinearLayout driverTop = horizontalRow();
        drvBtn = new Button(this);
        drvBtn.setOnClickListener(v -> cycleDriver());
        importDrvBtn = new Button(this);
        importDrvBtn.setText(R.string.btn_import_driver);
        importDrvBtn.setOnClickListener(v -> pickDriver());
        styleButton(drvBtn, false); styleButton(importDrvBtn, false);
        LinearLayout.LayoutParams driverCell = new LinearLayout.LayoutParams(0, dp(48), 1f);
        driverCell.rightMargin = dp(5);
        driverTop.addView(drvBtn, driverCell);
        LinearLayout.LayoutParams driverCell2 = new LinearLayout.LayoutParams(0, dp(48), 1f);
        driverCell2.leftMargin = dp(5);
        driverTop.addView(importDrvBtn, driverCell2);
        driver.addView(driverTop);

        LinearLayout driverBottom = horizontalRow();
        removeDrvBtn = new Button(this);
        removeDrvBtn.setText(R.string.btn_remove_driver);
        removeDrvBtn.setOnClickListener(v -> {
            SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
            VulkanDriverManager.CustomDriver cd = VulkanDriverManager.findSelected(this, p);
            if (cd != null) {
                VulkanDriverManager.remove(this, cd.id);
                p.edit().putString(VulkanDriverManager.PREF_DRIVER_MODE, "auto").apply();
                updateSettingButtons();
                status.setText(R.string.drv_removed);
            }
        });
        styleButton(removeDrvBtn, false);
        LinearLayout.LayoutParams driverCell3 = new LinearLayout.LayoutParams(0, dp(48), 1f);
        driverCell3.rightMargin = dp(5);
        driverBottom.addView(removeDrvBtn, driverCell3);
        LinearLayout.LayoutParams driverRowLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        driverRowLp.topMargin = dp(7);
        driver.addView(driverBottom, driverRowLp);
        vulkanDxvkPage.addView(driver);

        addGap(vulkanDxvkPage, 9);
        LinearLayout extra = card();
        extra.addView(sectionLabel(getString(R.string.ui_group_dxvk)));
        dxvkBackendBtn = new Button(this);
        dxvkBackendBtn.setOnClickListener(v -> {
            SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
            String current = p.getString(PREF_DXVK_BACKEND, "1.9.2");
            p.edit().putString(PREF_DXVK_BACKEND, "2.6.9".equals(current) ? "1.9.2" : "2.6.9").apply();
            updateSettingButtons();
        });
        textureCacheBtn = new Button(this);
        textureCacheBtn.setOnClickListener(v -> {
            SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
            int current = p.getInt(PREF_TEXTURE_CACHE_MB, 256);
            int next = current == 64 ? 128 : current == 128 ? 256 : current == 256 ? 512 : current == 512 ? 1024 : current == 1024 ? 2048 : 64;
            p.edit().putInt(PREF_TEXTURE_CACHE_MB, next).apply();
            updateSettingButtons();
        });
        dxvkAsyncBtn = new Button(this);
        dxvkAsyncBtn.setOnClickListener(v -> {
            SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
            p.edit().putBoolean(PREF_DXVK_ASYNC, !p.getBoolean(PREF_DXVK_ASYNC, true)).apply();
            updateSettingButtons();
        });
        fpsHudBtn = new Button(this);
        fpsHudBtn.setOnClickListener(v -> {
            SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
            p.edit().putBoolean(PREF_FPS_HUD, !p.getBoolean(PREF_FPS_HUD, false)).apply();
            updateSettingButtons();
        });
        presentModeBtn = new Button(this);
        presentModeBtn.setOnClickListener(v -> {
            SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
            String cur = p.getString(PREF_DXVK_PRESENT_MODE, "auto");
            String next = "auto".equals(cur) ? "mailbox" : "mailbox".equals(cur) ? "fifo" : "auto";
            p.edit().putString(PREF_DXVK_PRESENT_MODE, next).apply();
            updateSettingButtons();
        });
        frameLatencyBtn = new Button(this);
        frameLatencyBtn.setOnClickListener(v -> {
            SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
            int current = Math.max(1, Math.min(4, p.getInt(PREF_DXVK_FRAME_LATENCY, 2)));
            int next = current >= 4 ? 1 : current + 1;
            p.edit().putInt(PREF_DXVK_FRAME_LATENCY, next).apply();
            updateSettingButtons();
        });
        surfaceTransformBtn = new Button(this);
        surfaceTransformBtn.setOnClickListener(v -> {
            SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
            String current = p.getString(PREF_DXVK_SURFACE_TRANSFORM, "identity");
            p.edit().putString(PREF_DXVK_SURFACE_TRANSFORM,
                    "current".equals(current) ? "identity" : "current").apply();
            updateSettingButtons();
            status.setText(R.string.status_surface_transform_restart);
        });
        wsiTraceBtn = new Button(this);
        wsiTraceBtn.setOnClickListener(v -> {
            SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
            p.edit().putBoolean(PREF_WSI_TRACE, !p.getBoolean(PREF_WSI_TRACE, false)).apply();
            updateSettingButtons();
        });
        gpuProfileBtn = new Button(this);
        gpuProfileBtn.setOnClickListener(v -> {
            SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
            p.edit().putBoolean(PREF_GPU_PROFILE, !p.getBoolean(PREF_GPU_PROFILE, false)).apply();
            updateSettingButtons();
        });
        allLogsBtn = new Button(this);
        allLogsBtn.setOnClickListener(v -> {
            SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
            boolean enabled = !p.getBoolean(PREF_ALL_LOGS, false);
            p.edit().putBoolean(PREF_ALL_LOGS, enabled)
                    .putBoolean(PREF_WSI_TRACE, enabled)
                    .putBoolean(PREF_GPU_PROFILE, enabled).apply();
            updateSettingButtons();
            status.setText(enabled ? R.string.status_all_logs_enabled : R.string.status_all_logs_disabled);
        });
        styleButton(dxvkBackendBtn, false); styleButton(textureCacheBtn, false); styleButton(dxvkAsyncBtn, false);
        styleButton(fpsHudBtn, false); styleButton(presentModeBtn, false); styleButton(frameLatencyBtn, false); styleButton(surfaceTransformBtn, false); styleButton(wsiTraceBtn, false); styleButton(gpuProfileBtn, false); styleButton(allLogsBtn, false);
        extra.addView(dxvkBackendBtn, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(42)));
        LinearLayout.LayoutParams textureCacheLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(42));
        textureCacheLp.topMargin = dp(6);
        extra.addView(textureCacheBtn, textureCacheLp);
        LinearLayout.LayoutParams dxvkAsyncLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(42));
        dxvkAsyncLp.topMargin = dp(6);
        extra.addView(dxvkAsyncBtn, dxvkAsyncLp);
        LinearLayout.LayoutParams extraGap = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(42));
        extraGap.topMargin = dp(6);
        extra.addView(sectionLabel(getString(R.string.ui_group_rendering)));
        extra.addView(fpsHudBtn, extraGap);
        LinearLayout.LayoutParams presentModeLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(42));
        presentModeLp.topMargin = dp(6);
        extra.addView(presentModeBtn, presentModeLp);
        LinearLayout.LayoutParams frameLatencyLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(42));
        frameLatencyLp.topMargin = dp(6);
        extra.addView(frameLatencyBtn, frameLatencyLp);
        LinearLayout.LayoutParams surfaceTransformLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(42));
        surfaceTransformLp.topMargin = dp(6);
        extra.addView(surfaceTransformBtn, surfaceTransformLp);
        LinearLayout.LayoutParams wsiTraceLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(42));
        wsiTraceLp.topMargin = dp(6);
        // Detailed WSI and GPU tracing are now controlled together by the single full-logs switch.
        LinearLayout.LayoutParams gpuProfileLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(42));
        gpuProfileLp.topMargin = dp(6);

        vulkanDxvkPage.addView(extra);

        LinearLayout diagnostics = card();
        diagnostics.addView(sectionLabel(getString(R.string.ui_group_diagnostics)));
        LinearLayout.LayoutParams allLogsLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(46));
        allLogsLp.topMargin = dp(8);
        diagnostics.addView(allLogsBtn, allLogsLp);
        TextView asyncNote = new TextView(this);
        asyncNote.setText(R.string.ui_gpu_profile_note);
        asyncNote.setTextColor(Color.rgb(145,145,152));
        asyncNote.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10);
        asyncNote.setPadding(dp(3), dp(7), dp(3), 0);
        diagnostics.addView(asyncNote);
        LinearLayout.LayoutParams diagnosticsLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        diagnosticsLp.topMargin = dp(9);
        supportPage.addView(diagnostics, diagnosticsLp);
        controlsPage.addView(sectionLabel(getString(R.string.ui_group_controls)));
        LinearLayout controlsCard = card();
        controlsCard.addView(sectionLabel(getString(R.string.ui_group_controls)));
        touchBtn = new Button(this);
        touchBtn.setOnClickListener(v -> {
            SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
            String cur = p.getString(PREF_TOUCH, "auto");
            p.edit().putString(PREF_TOUCH, "auto".equals(cur) ? "on" : "on".equals(cur) ? "off" : "auto").apply();
            updateSettingButtons();
        });
        styleButton(touchBtn, false);
        controlsCard.addView(touchBtn, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(48)));
        controlsPage.addView(controlsCard);
        updateSettingButtons();

        // Support and maintenance controls are isolated on their own tab.
        LinearLayout support = card();
        support.addView(sectionLabel(getString(R.string.ui_group_support)));
        LinearLayout toolsRow = horizontalRow();
        if (BuildConfig.LAZY_JIT) {
            clearJitBtn = new Button(this);
            clearJitBtn.setOnClickListener(v -> {
                File u = userDir(this);
                deleteRecursive(jitCacheDir(this));
                deleteRecursive(new File(u, "dxvk_cache"));
                deleteRecursive(new File(u, "dxvk269_cache"));
                deleteRecursive(new File(u, "pak_disk_cache"));
                deleteRecursive(new File(u, "mesa_cache"));
                deleteRecursive(new File(u, "texture_cache"));
                deleteRecursive(new File(u, "vk_pipeline_cache"));
                deleteRecursive(new File(getCacheDir(), "mesa_cache"));
                deleteRecursive(new File(getCacheDir(), "texture_cache"));
                new File(u, "app_process64.dxvk-cache").delete();
                new File(u, "vk_pipeline.cache").delete();
                updateJitCacheButton();
                status.setText(R.string.status_jit_cache_cleared);
            });
            styleButton(clearJitBtn, false);
            clearJitBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10);
            toolsRow.addView(clearJitBtn, new LinearLayout.LayoutParams(0, dp(42), 1f));
            updateJitCacheButton();
        }
        copyLogBtn = new Button(this);
        copyLogBtn.setText(R.string.btn_copy_log);
        copyLogBtn.setOnClickListener(v -> copyRuntimeLog());
        styleButton(copyLogBtn, false);
        copyLogBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10);
        LinearLayout.LayoutParams copyLp = new LinearLayout.LayoutParams(0, dp(42), 1f);
        copyLp.leftMargin = dp(6);
        toolsRow.addView(copyLogBtn, copyLp);
        exportLogBtn = new Button(this);
        exportLogBtn.setText(R.string.btn_export_log);
        exportLogBtn.setOnClickListener(v -> exportRuntimeLog());
        styleButton(exportLogBtn, false);
        exportLogBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10);
        LinearLayout.LayoutParams exportLp = new LinearLayout.LayoutParams(0, dp(42), 1f);
        exportLp.leftMargin = dp(6);
        toolsRow.addView(exportLogBtn, exportLp);
        support.addView(toolsRow);
        importAotBtn = new Button(this);
        importAotBtn.setText(R.string.btn_import_aot_cache);
        styleButton(importAotBtn, false);
        importAotBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
        importAotBtn.setOnClickListener(v -> pickAotCache());
        LinearLayout.LayoutParams aotLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(42));
        aotLp.topMargin = dp(7);
        support.addView(importAotBtn, aotLp);

        helpView = new TextView(this);
        helpView.setTextColor(Color.rgb(145,145,152));
        helpView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 9);
        helpView.setText(R.string.ui_legal_footer);
        helpView.setPadding(0, dp(6), 0, 0);
        support.addView(helpView);
        LinearLayout.LayoutParams supportLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        supportLp.topMargin = dp(9);
        supportPage.addView(support, supportLp);

        FrameLayout screen = new FrameLayout(this);
        ImageView backdrop = new ImageView(this);
        backdrop.setImageResource(R.drawable.re2_background);
        backdrop.setScaleType(ImageView.ScaleType.CENTER_CROP);
        screen.addView(backdrop, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        View backdropShade = new View(this);
        backdropShade.setBackgroundColor(0x4404080D);
        screen.addView(backdropShade, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        LinearLayout footer = horizontalRow();
        footer.setGravity(android.view.Gravity.RIGHT | android.view.Gravity.CENTER_VERTICAL);
        footer.setPadding(0, dp(5), dp(4), dp(3));
        footer.setBackground(rounded(Color.argb(142, 8,10,14), Color.argb(105,150,155,166), 13));
        Button githubBtn = new Button(this);
        githubBtn.setText(R.string.btn_github);
        styleButton(githubBtn, false);
        githubBtn.setOnClickListener(v -> {
            try {
                startActivity(new Intent(Intent.ACTION_VIEW,
                        Uri.parse("https://github.com/Snap888/resident-evil-2-android")));
            } catch (Exception e) {
                status.setText("Unable to open GitHub: " + String.valueOf(e.getMessage()));
            }
        });
        Button exitBtn = new Button(this);
        exitBtn.setText(R.string.btn_exit);
        styleButton(exitBtn, false);
        exitBtn.setOnClickListener(v -> finishAffinity());
        LinearLayout.LayoutParams githubLp = new LinearLayout.LayoutParams(dp(112), dp(38));
        githubLp.leftMargin = dp(7);
        footer.addView(githubBtn, githubLp);
        LinearLayout.LayoutParams exitLp = new LinearLayout.LayoutParams(dp(100), dp(38));
        exitLp.leftMargin = dp(7);
        footer.addView(exitBtn, exitLp);
        root.addView(footer, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(48)));
        screen.addView(root, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        setContentView(screen);
        refresh();
        if (getIntent().getBooleanExtra("autostart", false) && GameImporter.installed(gameDir(this))) {
            startGame();
        }
    }

    private void applyImmersiveMode() {
        final int flags = View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                | View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_FULLSCREEN;
        getWindow().getDecorView().setSystemUiVisibility(flags);
        if (Build.VERSION.SDK_INT >= 28) {
            WindowManager.LayoutParams attrs = getWindow().getAttributes();
            attrs.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
            getWindow().setAttributes(attrs);
        }
    }

    @Override public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) applyImmersiveMode();
    }

    @Override protected void onResume() {
        super.onResume();
        activatePendingExternalGame();
        updateJitCacheButton();
        updateSettingButtons();
        if (externalGameBtn != null) {
            String uri = getSharedPreferences(PREFS, MODE_PRIVATE).getString(PREF_EXTERNAL_URI, null);
            externalGameBtn.setText(uri == null ? R.string.btn_run_external : R.string.btn_change_external);
        }
        if (play != null && importer == null) refresh();
    }

    private void refresh() {
        File obb = getObbDir();
        helpView.setText(R.string.ui_legal_footer);

        String externalPath = getSharedPreferences(PREFS, MODE_PRIVATE).getString(PREF_EXTERNAL_GAME, null);
        boolean externalSelected = externalPath != null;
        boolean externalOk = externalSelected && ExternalGameStorage.canReadGame(externalPath);
        File found = externalSelected && externalOk
                ? new File(ExternalGameStorage.findGameRoot(externalPath)) : gameDir(this);
        boolean ok = externalSelected ? externalOk : GameImporter.installed(found);
        List<File> packSearch = new ArrayList<>(allObbDirs(this));
        packSearch.add(GameImporter.HUB_FALLBACK);
        File pack = ok ? null : GameImporter.findPack(packSearch);
        if (pack != null && importer == null) { unpack(pack, pack::delete); return; }
        play.setEnabled(ok);
        if (ok) {
            String src;
            if (externalOk) src = getString(R.string.status_source_external);
            else if (isSdCard(this, found)) src = getString(R.string.status_source_sdcard);
            else if (obb != null && found.getAbsolutePath().startsWith(obb.getAbsolutePath())) src = getString(R.string.status_source_hub);
            else src = getString(R.string.status_source_internal);
            status.setText(getString(R.string.status_data_found, src, found.getAbsolutePath()));
        } else {
            status.setText(externalSelected ? R.string.external_game_not_found : R.string.status_no_data);
        }
    }

    private void setBusy(boolean busy) {
        String ext = getSharedPreferences(PREFS, MODE_PRIVATE).getString(PREF_EXTERNAL_GAME, null);
        boolean ready = ext != null ? ExternalGameStorage.canReadGame(ext) : GameImporter.installed(gameDir(this));
        play.setEnabled(!busy && ready);
        importBtn.setEnabled(!busy);
        packBtn.setEnabled(!busy);
        cancelBtn.setVisibility(busy ? View.VISIBLE : View.GONE);
        bar.setVisibility(busy ? View.VISIBLE : View.GONE);
    }

    private void unpack(File pack, Runnable afterwards) {
        setBusy(true);
        File dest = bestImportDir(this);
        importer = new GameImporter(this, dest, (file, done, total, bps) -> ui.post(() -> {
            bar.setProgress(total > 0 ? (int) (done * 1000 / total) : 0);
            String rate = bps > 0 ? String.format(Locale.ROOT, " (%.0f MB/s)", bps / 1e6) : "";
            status.setText(getString(R.string.progress_extracting, file, done / 1e9, total / 1e9, rate));
        }));
        final GameImporter imp = importer;
        final android.os.ParcelFileDescriptor pfd = packFd;
        new Thread(() -> {
            GameImporter.Result r;
            if (pfd != null) {
                try (java.io.FileInputStream fis = new java.io.FileInputStream(pfd.getFileDescriptor())) {
                    r = imp.extractPack(fis.getChannel(), afterwards);
                } catch (Exception e) {
                    r = new GameImporter.Result(false, getString(R.string.imp_extract_failed, String.valueOf(e.getMessage())));
                }
            } else {
                r = imp.extractPack(pack, afterwards);
            }
            final GameImporter.Result res = r;
            ui.post(() -> {
                importer = null;
                if (packFd != null) { try { packFd.close(); } catch (Exception ignored) { } packFd = null; }
                setBusy(false);
                refresh();
                boolean ok = GameImporter.installed(gameDir(this));
                play.setEnabled(ok);
                status.setText(ok ? getString(R.string.status_ready_to_play, res.message) : res.message);
            });
        }, "unpack").start();
    }

    private void startGame() {
        SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
        Intent i = new Intent(this, Re2Activity.class);
        String externalPath = p.getString(PREF_EXTERNAL_GAME, null);
        boolean useExternal = externalPath != null && ExternalGameStorage.canReadGame(externalPath);
        File selectedGame = useExternal
                ? new File(ExternalGameStorage.findGameRoot(externalPath)) : gameDir(this);
        i.putExtra("game_dir", selectedGame.getAbsolutePath());
        i.putExtra("game_storage", useExternal ? "removable-direct" : "app-storage");
        i.putExtra("user_dir", userDir(this).getAbsolutePath());
        i.putExtra("save_dir", saveDir(this).getAbsolutePath());
        i.putExtra("res_mode", p.getString(PREF_RES, defaultRes()));
        i.putExtra("gfx_preset", p.getString(PREF_PRESET, defaultPreset()));
        i.putExtra("fps_cap", p.getInt(PREF_FPS, defaultFps()));
        i.putExtra("touch_mode", p.getString(PREF_TOUCH, "auto"));
        i.putExtra("dxvk_async", p.getBoolean(PREF_DXVK_ASYNC, true));
        i.putExtra("dxvk_backend", p.getString(PREF_DXVK_BACKEND, "1.9.2"));
        i.putExtra("texture_cache_mb", p.getInt(PREF_TEXTURE_CACHE_MB, 256));
        i.putExtra("dxvk_frame_latency", Math.max(1, Math.min(4, p.getInt(PREF_DXVK_FRAME_LATENCY, 2))));
        i.putExtra("fps_hud", p.getBoolean(PREF_FPS_HUD, false));
        VulkanDriverManager.CustomDriver cd = VulkanDriverManager.findSelected(this, p);
        if (cd != null) {
            i.putExtra("vk_driver", "custom");
            i.putExtra("vk_dir", cd.dirPath);
            i.putExtra("vk_lib", cd.libName);
            i.putExtra("vk_name", cd.name);
        } else {
            i.putExtra("vk_driver", p.getString(VulkanDriverManager.PREF_DRIVER_MODE, "auto"));
        }
        startActivity(i);
    }

    private void pickPack() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        i.putExtra(Intent.EXTRA_MIME_TYPES, new String[] { "application/zip", "application/x-zip-compressed", "application/octet-stream" });
        startActivityForResult(i, PICK_PACK);
    }

    private void pickDriver() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        startActivityForResult(i, PICK_DRIVER);
    }

    private void pickFolder() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
        startActivityForResult(i, PICK_FOLDER);
    }

    private void pickExternalGameFolder() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
        i.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
        startActivityForResult(i, PICK_EXTERNAL_GAME);
    }

    private void requestAllFilesAccess() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R && !Environment.isExternalStorageManager()) {
            try {
                Intent i = new Intent(android.provider.Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                        Uri.parse("package:" + getPackageName()));
                startActivity(i);
            } catch (Exception e) {
                status.setText(getString(R.string.external_permission_failed, String.valueOf(e.getMessage())));
            }
        }
    }

    private void acceptExternalGameUri(Uri tree) {
        if (tree == null) return;
        try {
            getContentResolver().takePersistableUriPermission(
                    tree, Intent.FLAG_GRANT_READ_URI_PERMISSION);
        } catch (Exception ignored) { }
        getSharedPreferences(PREFS, MODE_PRIVATE).edit()
                .remove(PREF_EXTERNAL_GAME).remove(PREF_EXTERNAL_URI)
                .putString(PREF_PENDING_EXTERNAL_URI, tree.toString()).apply();
        // Direct POSIX launch is used only when Android exposes a filesystem path
        // and grants all-files access. Otherwise the selected SAF tree is imported.
        activatePendingExternalGame();
    }

    /* Direct removable-volume launch is retained for USB OTG and SD-card users.
     * For best performance, the regular Import Folder flow still copies data into
     * app-private storage and avoids shared-storage FUSE overhead. */
    private void importExternalGameTree(Uri tree, String sourcePath) {
        // Once SAF fallback begins, stop treating a previously selected native
        // path as active; otherwise onResume could repeatedly restart the import.
        getSharedPreferences(PREFS, MODE_PRIVATE).edit()
                .remove(PREF_EXTERNAL_GAME).remove(PREF_EXTERNAL_URI).apply();
        setBusy(true);
        File dest = bestImportDir(this);
        importer = new GameImporter(this, dest, (file, done, total, bps) -> ui.post(() -> {
            bar.setProgress(total > 0 ? (int) (done * 1000 / total) : 0);
            String rate = bps > 0 ? String.format(Locale.ROOT, " (%.0f MB/s)", bps / 1e6) : "";
            status.setText(getString(R.string.progress_copying, file, done / 1e9, total / 1e9, rate));
        }));
        final GameImporter imp = importer;
        new Thread(() -> {
            GameImporter.Result result = imp.importTree(tree);
            ui.post(() -> {
                if (importer == imp) importer = null;
                getSharedPreferences(PREFS, MODE_PRIVATE).edit()
                        .remove(PREF_PENDING_EXTERNAL_URI).apply();
                setBusy(false);
                refresh();
                if (!result.ok || !GameImporter.installed(gameDir(this))) status.setText(result.message);
                else status.setText(getString(R.string.status_ready_to_play,
                        getString(R.string.external_import_complete, sourcePath)));
            });
        }, "external-game-import").start();
    }

    private void activatePendingExternalGame() {
        SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
        String uriText = p.getString(PREF_PENDING_EXTERNAL_URI, null);
        if (uriText == null) uriText = p.getString(PREF_EXTERNAL_URI, null);
        if (uriText == null) return;
        Uri tree = Uri.parse(uriText);
        String path = ExternalGameStorage.resolveTreePath(tree);
        boolean directPathAllowed = path != null
                && (Build.VERSION.SDK_INT < Build.VERSION_CODES.R || Environment.isExternalStorageManager());
        String gameRoot = directPathAllowed ? ExternalGameStorage.findGameRoot(path) : null;
        if (gameRoot == null || !ExternalGameStorage.canReadGame(gameRoot)) {
            // SAF supports user-selected folders even when native POSIX access is
            // unavailable (USB providers, document providers and scoped storage).
            if (importer == null) {
                String sourceLabel = path != null ? path : tree.getAuthority();
                importExternalGameTree(tree, sourceLabel);
            }
            return;
        }
        p.edit().putString(PREF_EXTERNAL_GAME, gameRoot).putString(PREF_EXTERNAL_URI, uriText)
                .remove(PREF_PENDING_EXTERNAL_URI).apply();
        status.setText(getString(R.string.external_game_selected, gameRoot));
        refresh();
    }




    /** Select a generated RE2 ARM64 AOT bundle from local storage, SD card, or USB OTG. */
    private void pickAotCache() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        i.putExtra(Intent.EXTRA_MIME_TYPES, new String[] {
                "application/octet-stream", "application/x-binary", "application/bin"
        });
        startActivityForResult(i, PICK_AOT_CACHE);
    }

    private String queryDisplayName(Uri uri) {
        try (android.database.Cursor c = getContentResolver().query(
                uri, new String[] { android.provider.OpenableColumns.DISPLAY_NAME },
                null, null, null)) {
            if (c != null && c.moveToFirst()) {
                int col = c.getColumnIndex(android.provider.OpenableColumns.DISPLAY_NAME);
                if (col >= 0) return c.getString(col);
            }
        } catch (Exception ignored) { }
        return null;
    }

    /** Validate RE2JIT04/version-4 header and stream-copy the bundle without loading it into RAM. */
    private void importAotCache(Uri uri) {
        new Thread(() -> {
            File tmp = null;
            try {
                String name = queryDisplayName(uri);
                if (name == null || !name.matches(
                        "re2jit-v4-aarch64-aot-c[0-7]-t[0-3]-[0-9a-fA-F]{16}\\.bin")) {
                    throw new java.io.IOException("Unsupported AOT filename. Select re2jit-v4-aarch64-aot-...bin");
                }
                File dir = jitCacheDir(this);
                if (!dir.exists() && !dir.mkdirs()) throw new java.io.IOException("Cannot create JIT cache directory");
                File dest = new File(dir, name);
                tmp = new File(dir, name + ".importing");
                byte[] header = new byte[24];
                long total = 0;
                try (java.io.InputStream raw = getContentResolver().openInputStream(uri)) {
                    if (raw == null) throw new java.io.IOException("Cannot open selected file");
                    java.io.BufferedInputStream in = new java.io.BufferedInputStream(raw, 256 * 1024);
                    int off = 0;
                    while (off < header.length) {
                        int n = in.read(header, off, header.length - off);
                        if (n < 0) throw new java.io.IOException("AOT file is too small");
                        off += n;
                    }
                    if (header[0] != 'R' || header[1] != 'E' || header[2] != '2' || header[3] != 'J'
                            || header[4] != 'I' || header[5] != 'T' || header[6] != '0' || header[7] != '4'
                            || (header[8] & 0xff) != 4 || header[9] != 0 || header[10] != 0 || header[11] != 0) {
                        throw new java.io.IOException("Invalid RE2JIT04 / version 4 AOT header");
                    }
                    try (java.io.FileOutputStream out = new java.io.FileOutputStream(tmp)) {
                        out.write(header);
                        total += header.length;
                        byte[] buf = new byte[256 * 1024];
                        int n;
                        while ((n = in.read(buf)) != -1) {
                            out.write(buf, 0, n);
                            total += n;
                        }
                        out.getFD().sync();
                    }
                }
                if (total < 24) throw new java.io.IOException("AOT bundle is incomplete");
                if (dest.exists() && !dest.delete()) throw new java.io.IOException("Cannot replace existing AOT cache");
                if (!tmp.renameTo(dest)) throw new java.io.IOException("Cannot install AOT cache");
                final long size = total;
                ui.post(() -> status.setText(getString(R.string.status_aot_imported,
                        name, String.format(Locale.ROOT, "%.1f MB", size / (1024.0 * 1024.0)))));
            } catch (Exception e) {
                if (tmp != null) tmp.delete();
                final String error = String.valueOf(e.getMessage());
                ui.post(() -> status.setText(getString(R.string.status_aot_import_failed, error)));
            }
        }, "aot-import").start();
    }

    @Override protected void onActivityResult(int req, int res, Intent data) {
        super.onActivityResult(req, res, data);
        if (req == EXPORT_LOG && res == RESULT_OK && data != null && data.getData() != null) {
            Uri uri = data.getData();
            new Thread(() -> {
                try {
                    byte[] payload = buildExportLog().getBytes(StandardCharsets.UTF_8);
                    try (java.io.OutputStream os = getContentResolver().openOutputStream(uri, "wt")) {
                        if (os == null) throw new java.io.IOException("openOutputStream returned null");
                        os.write(payload);
                        os.flush();
                    }
                    int kb = Math.max(1, (payload.length + 1023) / 1024);
                    ui.post(() -> status.setText(getString(R.string.status_log_exported, kb)));
                } catch (Exception e) {
                    ui.post(() -> status.setText(getString(R.string.status_log_export_failed, String.valueOf(e.getMessage()))));
                }
            }, "log-export").start();
            return;
        }
        if (req == PICK_AOT_CACHE && res == RESULT_OK && data != null && data.getData() != null) {
            importAotCache(data.getData());
            return;
        }
        if (req == PICK_DRIVER && res == RESULT_OK && data != null && data.getData() != null) {
            Uri uri = data.getData();
            new Thread(() -> {
                try {
                    VulkanDriverManager.CustomDriver drv = VulkanDriverManager.importUri(this, uri);
                    getSharedPreferences(PREFS, MODE_PRIVATE).edit()
                            .putString(VulkanDriverManager.PREF_DRIVER_MODE, "custom:" + drv.id).apply();
                    ui.post(() -> {
                        updateSettingButtons();
                        status.setText(getString(R.string.drv_imported, drv.name));
                    });
                } catch (Exception e) {
                    ui.post(() -> status.setText(getString(R.string.drv_import_failed, String.valueOf(e.getMessage()))));
                }
            }, "drv-import").start();
            return;
        }
        if (req == PICK_PACK && res == RESULT_OK && data != null && data.getData() != null) {
            Uri doc = data.getData();
            try {
                packFd = getContentResolver().openFileDescriptor(doc, "r");
                if (packFd == null) { status.setText(R.string.status_pack_unreadable); return; }
                unpack(null, () -> {
                    try { android.provider.DocumentsContract.deleteDocument(getContentResolver(), doc); } catch (Exception ignored) { }
                });
            } catch (Exception e) {
                status.setText(getString(R.string.status_pack_unreadable_err, String.valueOf(e.getMessage())));
            }
            return;
        }
        if (req == PICK_EXTERNAL_GAME && res == RESULT_OK && data != null && data.getData() != null) {
            Uri tree = data.getData();
            try { getContentResolver().takePersistableUriPermission(tree, Intent.FLAG_GRANT_READ_URI_PERMISSION); }
            catch (Exception ignored) { }
            acceptExternalGameUri(tree);
            return;
        }
        if (req != PICK_FOLDER || res != RESULT_OK || data == null || data.getData() == null) return;
        Uri tree = data.getData();
        setBusy(true);
        File dest = bestImportDir(this);
        importer = new GameImporter(this, dest, (file, done, total, bps) -> ui.post(() -> {
            bar.setProgress(total > 0 ? (int) (done * 1000 / total) : 0);
            String rate = bps > 0 ? String.format(Locale.ROOT, " (%.0f MB/s)", bps / 1e6) : "";
            status.setText(getString(R.string.progress_copying, file, done / 1e9, total / 1e9, rate));
        }));
        new Thread(() -> {
            GameImporter.Result r = importer.importTree(tree);
            ui.post(() -> {
                importer = null;
                setBusy(false);
                refresh();
                if (!r.ok || !GameImporter.installed(gameDir(this))) status.setText(r.message);
                else status.setText(getString(R.string.status_ready_to_play, r.message));
            });
        }, "import").start();
    }
}
