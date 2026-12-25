package ch.plum.re2recomp;

import android.app.Activity;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Intent;
import android.content.SharedPreferences;
import android.graphics.Color;
import android.graphics.Typeface;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.util.TypedValue;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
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
    private static final int PICK_FOLDER = 1, PICK_PACK = 2, PICK_DRIVER = 3, EXPORT_LOG = 4, PICK_EXTERNAL_GAME = 5;
    static final String PREFS = "re2recomp";
    static final String PREF_RES = "res_mode";     // 540 | 720 | 900 | native
    static final String PREF_PRESET = "gfx_preset"; // low | balanced | high
    static final String PREF_FPS = "fps_cap";      // 30 | 60
    static final String PREF_TOUCH = "touch_mode"; // auto | on | off
    static final String PREF_DXVK_ASYNC = "dxvk_async"; // async pipeline compilation toggle
    static final String PREF_FPS_HUD = "fps_hud"; // in-game present-based FPS overlay
    private static final String PREF_EXTERNAL_GAME = "external_game_dir";
    private static final String PREF_EXTERNAL_URI = "external_game_uri";
    private static final String PREF_PENDING_EXTERNAL_URI = "pending_external_game_uri";

    private TextView status, helpView;
    private ProgressBar bar;
    private Button play, importBtn, packBtn, cancelBtn;
    private Button presetBtn, resBtn, fpsBtn, touchBtn, drvBtn, importDrvBtn, removeDrvBtn, clearJitBtn, copyLogBtn, exportLogBtn, externalGameBtn, dxvkAsyncBtn, perfBtn, fpsHudBtn;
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
                + dirSize(new File(u, "mesa_cache"))
                + dirSize(new File(getCacheDir(), "mesa_cache"))
                + dirSize(new File(u, "app_process64.dxvk-cache"))
                + dirSize(new File(u, "vk_pipeline.cache"));
        String sz = bytes <= 0L
                ? getString(R.string.status_jit_cache_empty)
                : String.format(Locale.ROOT, "%.1f MB", bytes / (1024.0 * 1024.0));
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
          .append(" touch=").append(p.getString(PREF_TOUCH, "auto")).append('\n');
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
        if (!isTaskRoot() && Intent.ACTION_MAIN.equals(getIntent().getAction())
                && getIntent().hasCategory(Intent.CATEGORY_LAUNCHER)) {
            finish();
            return;
        }
        for (File d : allImportDirs(this)) d.mkdirs();
        userDir(this).mkdirs();
        saveDir(this);

        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setPadding(dp(28), dp(22), dp(28), dp(22));
        col.setBackgroundColor(Color.rgb(18, 14, 16));

        TextView title = new TextView(this);
        title.setText(R.string.app_name);
        title.setTextColor(Color.rgb(218, 56, 58));
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 32);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        col.addView(title);

        TextView sub = new TextView(this);
        sub.setText(getString((!BuildConfig.LAZY_JIT || Re2Activity.hasBundledAot(this)) ? R.string.subtitle_aot : R.string.subtitle_lazy, BuildConfig.VERSION_NAME));
        sub.setTextColor(Color.rgb(182, 174, 170));
        sub.setPadding(0, 0, 0, dp(14));
        col.addView(sub);

        status = new TextView(this);
        status.setTextColor(Color.rgb(236, 232, 228));
        status.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        status.setPadding(0, 0, 0, dp(8));
        col.addView(status);

        bar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        bar.setMax(1000);
        bar.setVisibility(View.GONE);
        col.addView(bar, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(14)));

        LinearLayout.LayoutParams wp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f);

        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setPadding(0, dp(8), 0, 0);
        play = new Button(this);
        play.setText(R.string.btn_play);
        play.setOnClickListener(v -> startGame());
        importBtn = new Button(this);
        importBtn.setText(R.string.btn_import_folder);
        importBtn.setOnClickListener(v -> pickFolder());
        packBtn = new Button(this);
        packBtn.setText(R.string.btn_import_pack);
        packBtn.setOnClickListener(v -> pickPack());
        cancelBtn = new Button(this);
        cancelBtn.setText(R.string.btn_cancel);
        cancelBtn.setVisibility(View.GONE);
        cancelBtn.setOnClickListener(v -> { if (importer != null) importer.cancel(); });
        row.addView(play, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 0.8f));
        row.addView(importBtn, wp);
        row.addView(packBtn, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1.2f));
        row.addView(cancelBtn, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.MATCH_PARENT));
        col.addView(row);

        LinearLayout externalRow = new LinearLayout(this);
        externalRow.setOrientation(LinearLayout.HORIZONTAL);
        externalRow.setPadding(0, dp(6), 0, 0);
        externalGameBtn = new Button(this);
        externalGameBtn.setText(R.string.btn_run_external);
        externalGameBtn.setOnClickListener(v -> pickExternalGameFolder());
        externalGameBtn.setOnLongClickListener(v -> {
            getSharedPreferences(PREFS, MODE_PRIVATE).edit()
                    .remove(PREF_EXTERNAL_GAME).remove(PREF_EXTERNAL_URI).remove(PREF_PENDING_EXTERNAL_URI).apply();
            externalGameBtn.setText(R.string.btn_run_external);
            refresh();
            return true;
        });
        externalRow.addView(externalGameBtn, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        col.addView(externalRow);

        LinearLayout settingsRow1 = new LinearLayout(this);
        settingsRow1.setOrientation(LinearLayout.HORIZONTAL);
        settingsRow1.setPadding(0, dp(8), 0, 0);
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
            String next = "720".equals(cur) ? "900" : "900".equals(cur) ? "1080" : "1080".equals(cur) ? "native" : "native".equals(cur) ? "540" : "720";
            p.edit().putString(PREF_RES, next).apply();
            updateSettingButtons();
        });
        fpsBtn = new Button(this);
        fpsBtn.setOnClickListener(v -> {
            SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
            int next = p.getInt(PREF_FPS, defaultFps()) == 60 ? 30 : 60;
            p.edit().putInt(PREF_FPS, next).apply();
            updateSettingButtons();
        });
        settingsRow1.addView(presetBtn, wp);
        settingsRow1.addView(resBtn, wp);
        settingsRow1.addView(fpsBtn, wp);
        col.addView(settingsRow1);

        LinearLayout settingsRow2 = new LinearLayout(this);
        settingsRow2.setOrientation(LinearLayout.HORIZONTAL);
        settingsRow2.setPadding(0, dp(6), 0, 0);
        drvBtn = new Button(this);
        drvBtn.setOnClickListener(v -> cycleDriver());
        importDrvBtn = new Button(this);
        importDrvBtn.setText(R.string.btn_import_driver);
        importDrvBtn.setOnClickListener(v -> pickDriver());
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
        touchBtn = new Button(this);
        touchBtn.setOnClickListener(v -> {
            SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
            String cur = p.getString(PREF_TOUCH, "auto");
            String next = "auto".equals(cur) ? "on" : "on".equals(cur) ? "off" : "auto";
            p.edit().putString(PREF_TOUCH, next).apply();
            updateSettingButtons();
        });
        settingsRow2.addView(drvBtn, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1.3f));
        settingsRow2.addView(importDrvBtn, wp);
        settingsRow2.addView(removeDrvBtn, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.MATCH_PARENT));
        settingsRow2.addView(touchBtn, wp);
        col.addView(settingsRow2);

        LinearLayout settingsRow3 = new LinearLayout(this);
        settingsRow3.setOrientation(LinearLayout.HORIZONTAL);
        settingsRow3.setPadding(0, dp(6), 0, 0);
        dxvkAsyncBtn = new Button(this);
        dxvkAsyncBtn.setOnClickListener(v -> {
            SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
            p.edit().putBoolean(PREF_DXVK_ASYNC, !p.getBoolean(PREF_DXVK_ASYNC, true)).apply();
            updateSettingButtons();
        });
        settingsRow3.addView(dxvkAsyncBtn, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        col.addView(settingsRow3);

        LinearLayout performanceRow = new LinearLayout(this);
        performanceRow.setOrientation(LinearLayout.HORIZONTAL);
        performanceRow.setPadding(0, dp(6), 0, 0);
        perfBtn = new Button(this);
        perfBtn.setText(R.string.btn_performance_profile);
        perfBtn.setOnClickListener(v -> applyPerformanceProfile());
        performanceRow.addView(perfBtn, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        col.addView(performanceRow);

        LinearLayout fpsHudRow = new LinearLayout(this);
        fpsHudRow.setOrientation(LinearLayout.HORIZONTAL);
        fpsHudRow.setPadding(0, dp(6), 0, 0);
        fpsHudBtn = new Button(this);
        fpsHudBtn.setOnClickListener(v -> {
            SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
            p.edit().putBoolean(PREF_FPS_HUD, !p.getBoolean(PREF_FPS_HUD, false)).apply();
            updateSettingButtons();
        });
        fpsHudRow.addView(fpsHudBtn, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        col.addView(fpsHudRow);
        updateSettingButtons();

        LinearLayout toolsRow = new LinearLayout(this);
        toolsRow.setOrientation(LinearLayout.HORIZONTAL);
        toolsRow.setPadding(0, dp(6), 0, 0);
        if (BuildConfig.LAZY_JIT) {
            clearJitBtn = new Button(this);
            clearJitBtn.setOnClickListener(v -> {
                File u = userDir(this);
                deleteRecursive(jitCacheDir(this));
                deleteRecursive(new File(u, "dxvk_cache"));
                deleteRecursive(new File(u, "mesa_cache"));
                deleteRecursive(new File(getCacheDir(), "mesa_cache"));
                new File(u, "app_process64.dxvk-cache").delete();
                new File(u, "vk_pipeline.cache").delete();
                updateJitCacheButton();
                status.setText(R.string.status_jit_cache_cleared);
            });
            toolsRow.addView(clearJitBtn, wp);
            updateJitCacheButton();
        }
        copyLogBtn = new Button(this);
        copyLogBtn.setText(R.string.btn_copy_log);
        copyLogBtn.setOnClickListener(v -> copyRuntimeLog());
        toolsRow.addView(copyLogBtn, wp);
        exportLogBtn = new Button(this);
        exportLogBtn.setText(R.string.btn_export_log);
        exportLogBtn.setOnClickListener(v -> exportRuntimeLog());
        toolsRow.addView(exportLogBtn, wp);
        col.addView(toolsRow);

        helpView = new TextView(this);
        helpView.setTextColor(Color.rgb(164, 156, 154));
        helpView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        helpView.setPadding(0, dp(14), 0, 0);
        col.addView(helpView);

        ScrollView sv = new ScrollView(this);
        sv.setFillViewport(true);
        sv.setBackgroundColor(Color.rgb(18, 14, 16));
        sv.addView(col);
        setContentView(sv);
        refresh();
        if (getIntent().getBooleanExtra("autostart", false) && GameImporter.installed(gameDir(this))) {
            startGame();
        }
    }

    @Override protected void onResume() {
        super.onResume();
        activatePendingExternalGame();
        updateJitCacheButton();
        updateSettingButtons();
        if (externalGameBtn != null) {
            String path = getSharedPreferences(PREFS, MODE_PRIVATE).getString(PREF_EXTERNAL_GAME, null);
            externalGameBtn.setText(path == null ? R.string.btn_run_external : R.string.btn_change_external);
        }
        if (play != null && importer == null) refresh();
    }

    private void refresh() {
        File target = bestImportDir(this);
        String targetKind = getString(isSdCard(this, target) ? R.string.status_source_sdcard : R.string.status_source_internal);
        File obb = getObbDir();
        helpView.setText(getString(R.string.help_text,
                targetKind,
                GameImporter.freeBytes(target) / 1e9,
                target.getAbsolutePath(),
                obb != null ? obb.getAbsolutePath() : "Android/obb/ch.plum.re2recomp",
                saveDir(this).getAbsolutePath(),
                userDir(this).getAbsolutePath()));

        String externalPath = getSharedPreferences(PREFS, MODE_PRIVATE).getString(PREF_EXTERNAL_GAME, null);
        boolean externalSelected = externalPath != null;
        boolean externalOk = externalSelected && ExternalGameStorage.canReadGame(externalPath);
        File found = externalSelected ? new File(externalPath) : gameDir(this);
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
        File selectedGame = externalPath != null && ExternalGameStorage.canReadGame(externalPath) ? new File(externalPath) : gameDir(this);
        i.putExtra("game_dir", selectedGame.getAbsolutePath());
        i.putExtra("game_storage", externalPath != null && selectedGame.getAbsolutePath().equals(externalPath) ? "removable-direct" : "app-storage");
        i.putExtra("user_dir", userDir(this).getAbsolutePath());
        i.putExtra("save_dir", saveDir(this).getAbsolutePath());
        i.putExtra("res_mode", p.getString(PREF_RES, defaultRes()));
        i.putExtra("gfx_preset", p.getString(PREF_PRESET, defaultPreset()));
        i.putExtra("fps_cap", p.getInt(PREF_FPS, defaultFps()));
        i.putExtra("touch_mode", p.getString(PREF_TOUCH, "auto"));
        i.putExtra("dxvk_async", p.getBoolean(PREF_DXVK_ASYNC, true));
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
        String path = ExternalGameStorage.resolveTreePath(tree);
        if (path == null) { status.setText(R.string.external_unsupported_volume); return; }
        getSharedPreferences(PREFS, MODE_PRIVATE).edit().putString(PREF_PENDING_EXTERNAL_URI, tree.toString()).apply();
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R && !Environment.isExternalStorageManager()) {
            status.setText(R.string.external_permission_required);
            requestAllFilesAccess();
            return;
        }
        activatePendingExternalGame();
    }

    private void activatePendingExternalGame() {
        SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
        String uriText = p.getString(PREF_PENDING_EXTERNAL_URI, null);
        if (uriText == null) return;
        Uri tree = Uri.parse(uriText);
        String path = ExternalGameStorage.resolveTreePath(tree);
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R && !Environment.isExternalStorageManager()) return;
        if (path == null || !ExternalGameStorage.canReadGame(path)) {
            status.setText(R.string.external_game_not_found);
            return;
        }
        p.edit().putString(PREF_EXTERNAL_GAME, path).putString(PREF_EXTERNAL_URI, uriText)
                .remove(PREF_PENDING_EXTERNAL_URI).apply();
        status.setText(getString(R.string.external_game_selected, path));
        refresh();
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
