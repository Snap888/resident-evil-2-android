package ch.plum.re2recomp;

import android.content.SharedPreferences;
import android.graphics.Color;
import android.graphics.drawable.GradientDrawable;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.Process;
import android.os.SystemClock;
import android.util.DisplayMetrics;
import android.util.Log;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.RelativeLayout;
import android.widget.TextView;

import org.libsdl.app.SDLActivity;

import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;

/**
 * Runs Resident Evil 2 / Biohazard RE:2 via Clean-Room Cranelift Lazy JIT:
 * SDL3 hosts the Vulkan surface, input and audio; libmain.so hosts the Win64 runtime,
 * Cranelift ARM64 JIT, WASAPI audio sink, libadrenotools Vulkan loader, and Direct3D 11 via DXVK Native.
 */
public class Re2Activity extends SDLActivity {
    private PadView padView;
    private String touchMode = "auto";
    private LinearLayout bootOverlay;
    private TextView bootTitleView, bootSubView, fpsHudView;
    private boolean fpsHudEnabled;
    private long fpsHudLastFrames = -1L, fpsHudLastTime = 0L;
    private final Handler bootHandler = new Handler(Looper.getMainLooper());
    private final Handler fpsHudHandler = new Handler(Looper.getMainLooper());
    private final Runnable fpsHudPoll = new Runnable() {
        @Override public void run() {
            if (!fpsHudEnabled || fpsHudView == null) return;
            long now = SystemClock.elapsedRealtime();
            try {
                long[] stats = nativeBootStats();
                if (stats != null && stats.length >= 3) {
                    long frames = stats[2];
                    if (fpsHudLastFrames >= 0L && now > fpsHudLastTime && frames >= fpsHudLastFrames) {
                        float fps = (frames - fpsHudLastFrames) * 1000.0f / (now - fpsHudLastTime);
                        float frameMs = 1000.0f / Math.max(0.1f, fps);
                        fpsHudView.setText(getString(R.string.fps_hud_format, fps, frameMs));
                    } else {
                        fpsHudView.setText("FPS: --");
                    }
                    fpsHudLastFrames = frames;
                    fpsHudLastTime = now;
                }
            } catch (Throwable ignored) { }
            fpsHudHandler.postDelayed(this, 500L);
        }
    };
    private final Runnable bootPoll = new Runnable() {
        @Override public void run() {
            if (bootOverlay == null) return;
            long[] st = null;
            try { st = nativeBootStats(); } catch (Throwable ignored) { }
            if (st != null && st.length >= 3) {
                if (st[2] > 0) {
                    bootOverlay.setVisibility(View.GONE);
                    return;
                }
                long comp = st[0], cached = st[1];
                if (comp > 0) {
                    bootSubView.setText(getString(R.string.boot_jit_compiling, comp, cached));
                } else if (cached > 0) {
                    bootSubView.setText(getString(R.string.boot_jit_cached, cached));
                }
            }
            bootHandler.postDelayed(this, 400);
        }
    };

    private void applyImmersiveMode() {
        final int flags = View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                | View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_FULLSCREEN;
        getWindow().getDecorView().setSystemUiVisibility(flags);
        if (android.os.Build.VERSION.SDK_INT >= 28) {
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
        applyImmersiveMode();
    }

    @Override protected String[] getLibraries() {
        return new String[] { "SDL3", "main" };
    }

    static boolean hasBundledAot(android.content.Context ctx) {
        try {
            String[] list = ctx.getAssets().list("aot");
            if (list != null) {
                for (String f : list) {
                    if (f != null && f.endsWith(".bin")) return true;
                }
            }
            File externalFiles = ctx.getExternalFilesDir(null);
            File importedDir = externalFiles == null ? null : new File(new File(externalFiles, "user"), "jit_cache");
            File[] imported = importedDir == null ? null : importedDir.listFiles();
            if (imported != null) {
                for (File f : imported) {
                    if (f.isFile() && f.getName().matches(
                            "re2jit-v4-aarch64-aot-c[0-7]-t[0-3]-[0-9a-fA-F]{16}\\.bin")) return true;
                }
            }
        } catch (Throwable ignored) { }
        return false;
    }

    static void seedBundledAotCache(android.content.Context ctx, File cacheDir) {
        if (ctx == null || cacheDir == null) return;
        try {
            String[] list = ctx.getAssets().list("aot");
            if (list == null || list.length == 0) return;
            if (!cacheDir.exists()) cacheDir.mkdirs();
            byte[] buf = new byte[262144];
            for (String name : list) {
                if (name == null || !name.endsWith(".bin")) continue;
                File out = new File(cacheDir, name);
                long assetLen = -1;
                try (android.content.res.AssetFileDescriptor afd = ctx.getAssets().openFd("aot/" + name)) {
                    assetLen = afd.getLength();
                } catch (Throwable ignored) { }
                if (out.exists() && assetLen > 0 && out.length() >= assetLen) continue;
                File tmp = new File(cacheDir, name + ".tmp");
                try (InputStream is = ctx.getAssets().open("aot/" + name);
                     FileOutputStream fos = new FileOutputStream(tmp)) {
                    int n;
                    while ((n = is.read(buf)) > 0) fos.write(buf, 0, n);
                }
                if (out.exists()) out.delete();
                if (tmp.renameTo(out)) {
                    Log.i("RE2Recomp", "Seeded bundled ARM64 AOT bundle: " + out.getName() + " (" + (out.length() >> 20) + " MiB)");
                }
            }
        } catch (Throwable t) {
            Log.w("RE2Recomp", "seedBundledAotCache failed: " + t);
        }
    }

    @Override protected String[] getArguments() {
        String g = getIntent() != null ? getIntent().getStringExtra("game_dir") : null;
        String u = getIntent() != null ? getIntent().getStringExtra("user_dir") : null;
        String userPath = u != null ? u : Launcher.userDir(this).getAbsolutePath();
        String storage = getIntent() != null ? getIntent().getStringExtra("game_storage") : "app-storage";
        nativeSetenv("RE2_GAME_STORAGE", storage != null ? storage : "app-storage");
        // Keep pipeline caches isolated by backend, graphics preset, resolution and
        // Vulkan driver selection. DXVK validates the Vulkan cache header too, but the
        // profile directory prevents quality/driver experiments from sharing stale data.
        SharedPreferences cachePrefs = getSharedPreferences(Launcher.PREFS, MODE_PRIVATE);
        String profile = cacheProfileKey(cachePrefs);
        File dxvkStateCache = new File(new File(userPath, "dxvk_cache"), profile);
        File dxvk269Cache = new File(new File(userPath, "dxvk269_cache"), profile);
        boolean stateCacheReady = dxvkStateCache.isDirectory()
                || (dxvkStateCache.mkdirs() && dxvkStateCache.isDirectory());
        boolean dxvk269CacheReady = dxvk269Cache.isDirectory()
                || (dxvk269Cache.mkdirs() && dxvk269Cache.isDirectory());
        if (stateCacheReady) {
            nativeSetenv("DXVK_STATE_CACHE_PATH", dxvkStateCache.getAbsolutePath());
            Log.i("RE2Recomp", "DXVK 1.9.2 pipeline cache path: " + dxvkStateCache.getAbsolutePath());
        } else {
            Log.w("RE2Recomp", "Unable to create DXVK 1.9.2 cache directory: " + dxvkStateCache);
        }
        if (!dxvk269CacheReady) {
            Log.w("RE2Recomp", "Unable to create DXVK 2.6.9 cache directory: " + dxvk269Cache);
        } else {
            nativeSetenv("DXVK_STATE_CACHE_PATH_269", dxvk269Cache.getAbsolutePath());
            Log.i("RE2Recomp", "DXVK 2.6.9 pipeline cache path: " + dxvk269Cache.getAbsolutePath());
        }
        seedBundledAotCache(this, new File(userPath, "jit_cache"));
        return new String[] {
            g != null ? g : Launcher.gameDir(this).getAbsolutePath(),
            userPath
        };
    }

    private static String cacheKeyPart(String value) {
        if (value == null || value.isEmpty()) return "unknown";
        String safe = value.toLowerCase(java.util.Locale.ROOT).replaceAll("[^a-z0-9._-]+", "_");
        return safe.length() > 40 ? safe.substring(0, 40) : safe;
    }

    private static String cacheProfileKey(SharedPreferences prefs) {
        String preset = prefs.getString(Launcher.PREF_PRESET, "balanced");
        String resolution = prefs.getString(Launcher.PREF_RES, "720");
        String driver = prefs.getString(VulkanDriverManager.PREF_DRIVER_MODE, "auto");
        return "v3_" + cacheKeyPart(preset) + "_" + cacheKeyPart(resolution)
                + "_" + cacheKeyPart(driver) + "_" + cacheKeyPart(android.os.Build.DEVICE)
                + "_api" + android.os.Build.VERSION.SDK_INT
                + "_" + cacheKeyPart(android.os.Build.FINGERPRINT);
    }

    static native void nativeSetPad(int buttons, int lt, int rt, int lx, int ly, int rx, int ry);
    static native void nativeTap(float x, float y);
    static native void nativeLook(float dx, float dy);
    static native void nativeKey(int vk, boolean down);
    static native long[] nativeBootStats();
    static native void nativeRequestExit();

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        applyImmersiveMode();
        if (mSurface == null) return;
        android.content.Intent in = getIntent();
        SharedPreferences prefs = getSharedPreferences(Launcher.PREFS, MODE_PRIVATE);
        touchMode = (in != null && in.hasExtra("touch_mode")) ? in.getStringExtra("touch_mode") : prefs.getString(Launcher.PREF_TOUCH, "auto");
        if (mLayout != null) {
            padView = new PadView(this, touchMode);
            padView.setMenuListener(() -> new android.app.AlertDialog.Builder(Re2Activity.this)
                    .setTitle(R.string.overlay_exit_title)
                    .setMessage(R.string.overlay_exit_message)
                    .setNegativeButton(R.string.overlay_cancel, null)
                    .setPositiveButton(R.string.overlay_confirm_exit, (dialog, which) -> nativeRequestExit())
                    .show());
            mLayout.addView(padView,
                    new RelativeLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

            /* Non-blocking first-boot JIT compilation indicator; hides automatically on first Vulkan Present */
            bootOverlay = new LinearLayout(this);
            bootOverlay.setOrientation(LinearLayout.HORIZONTAL);
            bootOverlay.setGravity(Gravity.CENTER_VERTICAL);
            bootOverlay.setClickable(false);
            bootOverlay.setFocusable(false);
            int padH = Math.round(18 * getResources().getDisplayMetrics().density);
            int padV = Math.round(12 * getResources().getDisplayMetrics().density);
            bootOverlay.setPadding(padH, padV, padH, padV);
            GradientDrawable bg = new GradientDrawable();
            bg.setColor(Color.argb(205, 14, 16, 22));
            bg.setCornerRadius(14 * getResources().getDisplayMetrics().density);
            bg.setStroke(2, Color.argb(120, 218, 56, 58));
            bootOverlay.setBackground(bg);

            ProgressBar spinner = new ProgressBar(this);
            int spSize = Math.round(28 * getResources().getDisplayMetrics().density);
            LinearLayout.LayoutParams spLp = new LinearLayout.LayoutParams(spSize, spSize);
            spLp.rightMargin = Math.round(14 * getResources().getDisplayMetrics().density);
            bootOverlay.addView(spinner, spLp);

            LinearLayout col = new LinearLayout(this);
            col.setOrientation(LinearLayout.VERTICAL);
            bootTitleView = new TextView(this);
            bootTitleView.setText(R.string.boot_jit_title);
            bootTitleView.setTextColor(Color.WHITE);
            bootTitleView.setTextSize(14f);
            bootSubView = new TextView(this);
            bootSubView.setText(R.string.boot_jit_init);
            bootSubView.setTextColor(Color.argb(210, 200, 205, 215));
            bootSubView.setTextSize(12f);
            col.addView(bootTitleView);
            col.addView(bootSubView);
            bootOverlay.addView(col);

            RelativeLayout.LayoutParams olp = new RelativeLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            olp.addRule(RelativeLayout.CENTER_IN_PARENT);
            mLayout.addView(bootOverlay, olp);
            bootHandler.postDelayed(bootPoll, 500);
        }

        fpsHudEnabled = (in != null && in.hasExtra("fps_hud"))
                ? in.getBooleanExtra("fps_hud", false)
                : prefs.getBoolean(Launcher.PREF_FPS_HUD, false);
        if (fpsHudEnabled && mLayout != null) {
            fpsHudView = new TextView(this);
            fpsHudView.setText("FPS: --");
            fpsHudView.setTextColor(Color.WHITE);
            fpsHudView.setTextSize(14f);
            fpsHudView.setTypeface(android.graphics.Typeface.DEFAULT_BOLD);
            int hudPad = Math.round(10 * getResources().getDisplayMetrics().density);
            fpsHudView.setPadding(hudPad, hudPad / 2, hudPad, hudPad / 2);
            GradientDrawable hudBg = new GradientDrawable();
            hudBg.setColor(Color.argb(190, 12, 14, 18));
            hudBg.setCornerRadius(8 * getResources().getDisplayMetrics().density);
            hudBg.setStroke(1, Color.argb(150, 255, 255, 255));
            fpsHudView.setBackground(hudBg);
            fpsHudView.setClickable(false);
            fpsHudView.setFocusable(false);
            RelativeLayout.LayoutParams flp = new RelativeLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            flp.addRule(RelativeLayout.ALIGN_PARENT_TOP);
            flp.addRule(RelativeLayout.ALIGN_PARENT_LEFT);
            int margin = Math.round(12 * getResources().getDisplayMetrics().density);
            flp.setMargins(margin, margin, 0, 0);
            mLayout.addView(fpsHudView, flp);
            fpsHudHandler.postDelayed(fpsHudPoll, 750L);
            Log.i("RE2Recomp", "FPS HUD enabled (DXGI Present counter)");
        }

        /* Accessible saves in Android/media/<pkg>/saves */
        String saveDir = (in != null && in.hasExtra("save_dir")) ? in.getStringExtra("save_dir") : Launcher.saveDir(this).getAbsolutePath();
        nativeSetenv("W64_SAVEDIR", saveDir);

        /* Graphics preset & FPS cap */
        String preset = (in != null && in.hasExtra("gfx_preset")) ? in.getStringExtra("gfx_preset") : prefs.getString(Launcher.PREF_PRESET, "balanced");
        int fpsCap = (in != null && in.hasExtra("fps_cap")) ? in.getIntExtra("fps_cap", 60) : prefs.getInt(Launcher.PREF_FPS, 60);
        nativeSetenv("W64_GFX_PRESET", preset);
        nativeSetenv("W64_FPS_CAP", String.valueOf(fpsCap));
        /* Keep diagnostic instrumentation out of the normal gameplay hot path.
         * WSI/GPU profiling remains explicitly opt-in from the launcher. */
        boolean allLogs = prefs.getBoolean(Launcher.PREF_ALL_LOGS, false);
        nativeSetenv("HP_FRAME_PROFILER", allLogs ? "1" : "0");
        nativeSetenv("HP_GPU_TIMESTAMPS", allLogs ? "1" : "0");
        nativeSetenv("HP_STUTTER", allLogs ? "1" : "0");
        nativeSetenv("HP_D3D11_PROFILE", allLogs ? "1" : "0");
        /* Per-COM-call CPU sampling adds work to millions of hot calls. Keep it
         * independently opt-in instead of coupling it to Full diagnostics. */
        nativeSetenv("HP_NATIVE_FAST_PROFILE", "0");
        nativeSetenv("HP_THREAD_PROFILE", allLogs ? "1" : "0");
        /* Sample guest RIPs to identify hot RE Engine functions across workers. */
        nativeSetenv("W64_PROF", allLogs ? "1" : "0");
        nativeSetenv("HP_GUEST_PROFILE", allLogs ? "1" : "0");
        nativeSetenv("RE2_JIT_PROFILE", allLogs ? "1" : "0");
        nativeSetenv("HP_PACER_TRACE", allLogs ? "1" : "0");
        nativeSetenv("RE2_PAK_PROFILE", allLogs ? "1" : "0");
        Log.i("RE2Recomp", "Full diagnostics: " + (allLogs ? "ON" : "OFF"));
        /* Keep expensive guest-thread / media-foundation tracing opt-in. These
         * diagnostics were useful for the old loading hang, but should not run
         * continuously during normal gameplay or inflate the log/CPU overhead. */
        String dxvkBackend = (in != null && in.hasExtra("dxvk_backend"))
                ? in.getStringExtra("dxvk_backend")
                : prefs.getString(Launcher.PREF_DXVK_BACKEND, "1.9.2");
        nativeSetenv("RE2_DXVK_BACKEND", dxvkBackend != null ? dxvkBackend : "1.9.2");
        int textureCacheMb = (in != null && in.hasExtra("texture_cache_mb"))
                ? in.getIntExtra("texture_cache_mb", 256)
                : prefs.getInt(Launcher.PREF_TEXTURE_CACHE_MB, 256);
        if (textureCacheMb != 64 && textureCacheMb != 128 && textureCacheMb != 256 && textureCacheMb != 512 && textureCacheMb != 1024 && textureCacheMb != 2048) textureCacheMb = 256;
        nativeSetenv("HP_TEXTURE_CACHE_LIMIT_MB", String.valueOf(textureCacheMb));
        Log.i("RE2Recomp", "DXVK immutable texture cache budget: " + textureCacheMb + " MiB");
        Log.i("RE2Recomp", "DXVK backend requested: " + dxvkBackend);
        boolean dxvkAsync = (in != null && in.hasExtra("dxvk_async"))
                ? in.getBooleanExtra("dxvk_async", true)
                : prefs.getBoolean(Launcher.PREF_DXVK_ASYNC, true);
        nativeSetenv("DXVK_ASYNC", dxvkAsync ? "1" : "0");
        nativeSetenv("RE2_DXVK_COMPILER_THREADS", "1");
        int dxvkFrameLatency = (in != null && in.hasExtra("dxvk_frame_latency"))
                ? in.getIntExtra("dxvk_frame_latency", 2)
                : prefs.getInt(Launcher.PREF_DXVK_FRAME_LATENCY, 2);
        dxvkFrameLatency = Math.max(1, Math.min(4, dxvkFrameLatency));
        nativeSetenv("RE2_DXVK_FRAME_LATENCY", String.valueOf(dxvkFrameLatency));

        /*
         * Apply the supported DXVK-GPLALL 2.6.9 profile explicitly.
         * DXVK_ASYNC above controls this Android port's two-worker async
         * pipeline compiler; dxvk.numCompilerThreads controls GPL compilation.
         * Keep relaxed UAV barriers disabled for correctness.
         */
        if ("2.6.9".equals(dxvkBackend)) {
            String dxvkConfig =
                    "d3d11.disableMsaa=True;"
                    + "d3d11.relaxedBarriers=False;"
                    + "d3d11.relaxedGraphicsBarriers=False;"
                    + "dxvk.zeroMappedMemory=False;"
                    + "dxgi.maxFrameLatency=" + dxvkFrameLatency + ";"
                    + "dxvk.enableGraphicsPipelineLibrary=Auto;"
                    + "dxvk.numCompilerThreads=1;"
                    + "dxvk.gplAsyncCache=True";
            nativeSetenv("DXVK_CONFIG", dxvkConfig);
            Log.i("RE2Recomp", "DXVK 2.6.9 config applied: MSAA=off, relaxed barriers=off, "
                    + "GPL=Auto, GPL compiler threads=1, GPL async cache=on, frame latency="
                    + dxvkFrameLatency + ", async=" + (dxvkAsync ? "on" : "off"));
        } else {
            /* Keep the lean 1.9.2 backend as the default and cap its shader
             * compiler fan-out as well; this is a per-process config only. */
            nativeSetenv("DXVK_CONFIG", "");
            Log.i("RE2Recomp", "DXVK 1.9.2 selected: compiler threads=1 via dxvk.conf; GPLALL config skipped");
        }
        nativeSetenv("RE2_JIT_MAX_PARALLEL", "1");
        Log.i("RE2Recomp", "Lazy JIT parallel compilation limit: 1");
        Log.i("RE2Recomp", "DXVK async pipeline compilation: " + (dxvkAsync ? "ON" : "OFF"));
        String presentMode = prefs.getString(Launcher.PREF_DXVK_PRESENT_MODE, "auto");
        nativeSetenv("RE2_DXVK_PRESENT_MODE", presentMode != null ? presentMode : "auto");
        nativeSetenv("RE2_DXVK_PRETRANSFORM", "identity");
        Log.i("RE2Recomp", "DXVK Android surface preTransform: identity; current-transform A/B disabled until full extent and viewport rotation is implemented");
        boolean wsiTrace = allLogs || prefs.getBoolean(Launcher.PREF_WSI_TRACE, false);
        nativeSetenv("RE2_WSI_TRACE", wsiTrace ? "1" : "0");
        boolean gpuProfile = "2.6.9".equals(dxvkBackend) && (allLogs || prefs.getBoolean(Launcher.PREF_GPU_PROFILE, false));
        nativeSetenv("RE2_GPU_PROFILE", gpuProfile ? "1" : "0");
        /* Enable detailed CPU-side frame percentiles only in the explicit GPU-profile
         * diagnostic mode; the normal render hot path remains free of profiler syscalls. */
        nativeSetenv("HP_FRAME_PROFILER", wsiTrace ? "1" : "0");
        nativeSetenv("HP_DXVK_MULTIDRAW_TRACE", allLogs ? "1" : "0");
        nativeSetenv("HP_DXVK_STAGING_TRACE", allLogs && "2.6.9".equals(dxvkBackend) ? "1" : "0");
        nativeSetenv("HP_DXVK_UPLOAD_TRACE", allLogs && "2.6.9".equals(dxvkBackend) ? "1" : "0");
        Log.i("RE2Recomp", "DXVK present mode: " + presentMode + "; WSI trace: " + (wsiTrace ? "ON" : "OFF")
                + "; GPU timestamps: " + (gpuProfile ? "ON" : "OFF"));
        android.view.WindowManager.LayoutParams lp = getWindow().getAttributes();
        /* Most 120 Hz OLED panels reject 30 Hz and fall back to 120 Hz; request 60 Hz (exact 2x divider) for 30 FPS. */
        lp.preferredRefreshRate = (fpsCap <= 30) ? 60f : (float) fpsCap;
        getWindow().setAttributes(lp);

        /* Vulkan driver selection (Auto / Bundled Turnip / System / Custom .zip/.so) */
        File vkTmp = new File(getCacheDir(), "adrenotools");
        vkTmp.mkdirs();
        nativeSetenv("RE2_VK_TEMP_DIR", vkTmp.getAbsolutePath());
        File mesaCache = new File(new File(getCacheDir(), "mesa_cache"), cacheProfileKey(prefs));
        mesaCache.mkdirs();
        nativeSetenv("RE2_MESA_CACHE_DIR", mesaCache.getAbsolutePath());
        // Bound Mesa shader storage independently; the global quota remains a final safety net.
        nativeSetenv("MESA_SHADER_CACHE_MAX_SIZE", "4G");
        nativeSetenv("MESA_SHADER_CACHE_SHOW_STATS", "true");
        // Enforce one 35 GiB budget across DXVK 1.9.2/2.6.9, Vulkan pipelines, Mesa shaders and texture-cache roots.
        String cacheUserPath = (in != null && in.hasExtra("user_dir"))
                ? in.getStringExtra("user_dir") : Launcher.userDir(this).getAbsolutePath();
        GraphicsCacheQuota.enforce(new File(cacheUserPath), getCacheDir());
        String vkMode = (in != null && in.hasExtra("vk_driver")) ? in.getStringExtra("vk_driver") : null;
        if ("custom".equals(vkMode)) {
            nativeSetenv("RE2_VK_DRIVER", "custom");
            nativeSetenv("RE2_VK_DRIVER_DIR", in.getStringExtra("vk_dir"));
            nativeSetenv("RE2_VK_DRIVER_LIB", in.getStringExtra("vk_lib"));
            nativeSetenv("RE2_VK_DRIVER_NAME", in.getStringExtra("vk_name"));
        } else if (vkMode != null) {
            nativeSetenv("RE2_VK_DRIVER", vkMode);
        } else {
            VulkanDriverManager.CustomDriver cd = VulkanDriverManager.findSelected(this, prefs);
            if (cd != null) {
                nativeSetenv("RE2_VK_DRIVER", "custom");
                nativeSetenv("RE2_VK_DRIVER_DIR", cd.dirPath);
                nativeSetenv("RE2_VK_DRIVER_LIB", cd.libName);
                nativeSetenv("RE2_VK_DRIVER_NAME", cd.name);
            } else {
                nativeSetenv("RE2_VK_DRIVER", prefs.getString(VulkanDriverManager.PREF_DRIVER_MODE, "auto"));
            }
        }

        /* Internal render resolution scaling (preserving exact device aspect ratio) */
        String resMode = (in != null && in.hasExtra("res_mode")) ? in.getStringExtra("res_mode") : prefs.getString(Launcher.PREF_RES, "720");
        DisplayMetrics dm = new DisplayMetrics();
        getWindowManager().getDefaultDisplay().getRealMetrics(dm);
        int w = Math.max(dm.widthPixels, dm.heightPixels), h = Math.min(dm.widthPixels, dm.heightPixels);
        /* Preserve physical display size separately from the capped SurfaceView render size.
         * RE Engine mobile quality policy uses the panel class to enable Adreno 7xx temporal
         * interlacing even when the user selects a 720p render surface. */
        nativeSetenv("W64_DISPLAY_SIZE", w + "x" + h);
        if (!"native".equals(resMode)) {
            int maxW = "540".equals(resMode) ? 960 : "900".equals(resMode) ? 1600 : "1080".equals(resMode) ? 1920 : "1366".equals(resMode) ? 1366 : 1280;
            if (w > maxW) {
                int sw = maxW, sh = Math.round((float) h * maxW / w / 4f) * 4;
                Log.i("RE2Recomp", "render surface " + sw + "x" + sh + " (display " + w + "x" + h + ")");
                mSurface.setLayoutParams(new RelativeLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
                mSurface.getHolder().setFixedSize(sw, sh);
                nativeSetenv("W64_RENDER_SIZE", sw + "x" + sh);
            }
        }
    }

    @Override public boolean dispatchKeyEvent(KeyEvent event) {
        int kc = event.getKeyCode();
        if (kc == KeyEvent.KEYCODE_BACK) {
            if (event.getAction() == KeyEvent.ACTION_DOWN) nativeKey(0x1B /* VK_ESCAPE */, true);
            else if (event.getAction() == KeyEvent.ACTION_UP) nativeKey(0x1B /* VK_ESCAPE */, false);
            return true;
        }
        if ("auto".equals(touchMode) && padView != null && event.getDeviceId() > 0
                && kc != KeyEvent.KEYCODE_VOLUME_UP && kc != KeyEvent.KEYCODE_VOLUME_DOWN && kc != KeyEvent.KEYCODE_VOLUME_MUTE) {
            InputDevice d = event.getDevice();
            if (d != null && ((d.getSources() & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
                    || (d.getSources() & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK)) {
                padView.hideForGamepad();
            }
        }
        return super.dispatchKeyEvent(event);
    }

    @Override public boolean dispatchGenericMotionEvent(MotionEvent event) {
        if ("auto".equals(touchMode) && padView != null && event.getDeviceId() > 0
                && (event.getSource() & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK) {
            padView.hideForGamepad();
        }
        return super.dispatchGenericMotionEvent(event);
    }

    @Override protected void onDestroy() {
        bootHandler.removeCallbacks(bootPoll);
        fpsHudHandler.removeCallbacks(fpsHudPoll);
        super.onDestroy();
        /* Clean native process teardown so relaunch never hits SDL single-window state */
        Process.killProcess(Process.myPid());
    }
}
