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
 * Runs Resident Evil 3 / Biohazard RE:3 via Clean-Room Cranelift Lazy JIT:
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
                    Log.i("RE3Recomp", "Seeded bundled ARM64 AOT bundle: " + out.getName() + " (" + (out.length() >> 20) + " MiB)");
                }
            }
        } catch (Throwable t) {
            Log.w("RE3Recomp", "seedBundledAotCache failed: " + t);
        }
    }

    // DXVK 2.6.9 configuration is generated once by android/native/android_main.c.
    // Do not pre-write dxvk.conf here: native initialization is the sole owner, which
    // prevents Java's maxFrameLatency value from being silently overwritten.

    @Override protected String[] getArguments() {
        String g = getIntent() != null ? getIntent().getStringExtra("game_dir") : null;
        String u = getIntent() != null ? getIntent().getStringExtra("user_dir") : null;
        String userPath = u != null ? u : Launcher.userDir(this).getAbsolutePath();
        String storage = getIntent() != null ? getIntent().getStringExtra("game_storage") : "app-storage";
        nativeSetenv("RE2_GAME_STORAGE", storage != null ? storage : "app-storage");
        SharedPreferences resourceCachePrefs = getSharedPreferences(Launcher.PREFS, MODE_PRIVATE);
        nativeSetenv("RE2_PAK_DISK_CACHE", resourceCachePrefs.getBoolean(Launcher.PREF_PAK_DISK_CACHE, true) ? "1" : "0");
        nativeSetenv("RE2_PAK_DISK_CACHE_WAIT", resourceCachePrefs.getBoolean(Launcher.PREF_PAK_DISK_CACHE_WAIT, false) ? "1" : "0");
        SharedPreferences cachePrefs = getSharedPreferences(Launcher.PREFS, MODE_PRIVATE);
        String cacheBackend = (getIntent() != null && getIntent().hasExtra("dxvk_backend"))
                ? getIntent().getStringExtra("dxvk_backend")
                : cachePrefs.getString(Launcher.PREF_DXVK_BACKEND, "2.6.9");
        String cacheDriverMode = (getIntent() != null && getIntent().hasExtra("vk_driver"))
                ? getIntent().getStringExtra("vk_driver")
                : cachePrefs.getString(VulkanDriverManager.PREF_DRIVER_MODE, "auto");
        String cacheDriverName = null;
        String cacheDriverLibrary = null;
        String cacheDriverDirectory = null;
        if (getIntent() != null && "custom".equals(cacheDriverMode)) {
            cacheDriverName = getIntent().getStringExtra("vk_name");
            cacheDriverLibrary = getIntent().getStringExtra("vk_lib");
            cacheDriverDirectory = getIntent().getStringExtra("vk_dir");
        } else if (getIntent() == null || !getIntent().hasExtra("vk_driver")) {
            VulkanDriverManager.CustomDriver selectedDriver = VulkanDriverManager.findSelected(this, cachePrefs);
            if (selectedDriver != null) {
                cacheDriverMode = "custom";
                cacheDriverName = selectedDriver.name;
                cacheDriverLibrary = selectedDriver.libName;
                cacheDriverDirectory = selectedDriver.dirPath;
            }
        }
        if (cacheDriverDirectory != null && cacheDriverLibrary != null) {
            File driverBinary = new File(cacheDriverDirectory, cacheDriverLibrary);
            cacheDriverLibrary += "|path=" + driverBinary.getAbsolutePath()
                    + "|size=" + driverBinary.length()
                    + "|mtime=" + driverBinary.lastModified();
        }
        ShaderCacheManager.Paths shaderCaches = ShaderCacheManager.prepare(
                this, new File(userPath), cacheDriverMode, cacheDriverName, cacheDriverLibrary);
        nativeSetenv("RE2_MESA_CACHE_DIR", shaderCaches.mesa.getAbsolutePath());
        nativeSetenv("MESA_SHADER_CACHE_DIR", shaderCaches.mesa.getAbsolutePath());
        nativeSetenv("MESA_SHADER_CACHE_MAX_SIZE", "1G");
        nativeSetenv("MESA_SHADER_CACHE_DISABLE", "0");
        // Ask Mesa/Turnip to report disk-cache hit/miss totals when its cache is finalized.
        // Pipeline-cache blobs and DXVK state-cache files remain separate formats.
        nativeSetenv("MESA_SHADER_CACHE_SHOW_STATS", "true");
        nativeSetenv("DXVK_STATE_CACHE_PATH", shaderCaches.activeDxvk(cacheBackend).getAbsolutePath());
        nativeSetenv("DXVK_STATE_CACHE_PATH_269", shaderCaches.dxvk269.getAbsolutePath());
        Log.i("RE3Recomp", "Shader cache manager ready: key=" + shaderCaches.key
                + " backend=" + cacheBackend + " Mesa=" + shaderCaches.mesa.getAbsolutePath()
                + " DXVK=" + shaderCaches.activeDxvk(cacheBackend).getAbsolutePath());
        // Prime existing device/driver-compatible cache files before native DXVK startup.
        // This is bounded read-only I/O; missing game pipelines are still compiled by DXVK.
        ShaderCachePrewarmer.buildAndPrewarm(shaderCaches, cacheBackend);
        seedBundledAotCache(this, new File(userPath, "jit_cache"));
        return new String[] {
            g != null ? g : Launcher.gameDir(this).getAbsolutePath(),
            userPath
        };
    }

    static native void nativeSetPad(int buttons, int lt, int rt, int lx, int ly, int rx, int ry);
    static native void nativeTap(float x, float y);
    static native void nativeLook(float dx, float dy);
    static native void nativeKey(int vk, boolean down);
    static native long[] nativeBootStats();

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        applyImmersiveMode();
        if (mSurface == null) return;
        android.content.Intent in = getIntent();
        SharedPreferences prefs = getSharedPreferences(Launcher.PREFS, MODE_PRIVATE);
        touchMode = (in != null && in.hasExtra("touch_mode")) ? in.getStringExtra("touch_mode") : prefs.getString(Launcher.PREF_TOUCH, "auto");
        if (mLayout != null) {
            padView = new PadView(this, touchMode);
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
            Log.i("RE3Recomp", "FPS HUD enabled (DXGI Present counter)");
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
        nativeSetenv("HP_FRAME_PROFILER", "0");
        nativeSetenv("HP_GPU_TIMESTAMPS", "0");
        boolean gpuProfile = (in != null && in.hasExtra("gpu_profile"))
                ? in.getBooleanExtra("gpu_profile", false)
                : prefs.getBoolean(Launcher.PREF_GPU_PROFILE, false);
        nativeSetenv("RE2_GPU_PROFILE", gpuProfile ? "1" : "0");
        Log.i("RE3Recomp", "DXVK GPU workload profiler requested: " + (gpuProfile ? "ON" : "OFF"));
        /* Pipeline-compilation timing hooks are diagnostic only; keep them out
         * of the default gameplay path. Enable explicitly for a profiling run. */
        nativeSetenv("HP_STUTTER", "0");
        /* Render-target enumeration was only useful while validating FSR hooks.
         * It takes a mutex and queries D3D11 resources; keep it out of gameplay. */
        nativeSetenv("HP_FSR_TELEMETRY", "0");
        /* Keep expensive guest-thread / media-foundation tracing opt-in. These
         * diagnostics were useful for the old loading hang, but should not run
         * continuously during normal gameplay or inflate the log/CPU overhead. */
        String dxvkBackend = (in != null && in.hasExtra("dxvk_backend"))
                ? in.getStringExtra("dxvk_backend")
                : prefs.getString(Launcher.PREF_DXVK_BACKEND, "2.6.9");
        nativeSetenv("RE2_DXVK_BACKEND", dxvkBackend != null ? dxvkBackend : "2.6.9");
        Log.i("RE3Recomp", "DXVK backend requested: " + dxvkBackend);
        boolean dxvkAsync = (in != null && in.hasExtra("dxvk_async"))
                ? in.getBooleanExtra("dxvk_async", true)
                : prefs.getBoolean(Launcher.PREF_DXVK_ASYNC, true);
        nativeSetenv("DXVK_ASYNC", dxvkAsync ? "1" : "0");
        int dxvkCompilerThreads = (in != null && in.hasExtra("dxvk_compiler_threads"))
                ? in.getIntExtra("dxvk_compiler_threads", 2)
                : prefs.getInt(Launcher.PREF_DXVK_COMPILER_THREADS, 2);
        dxvkCompilerThreads = Math.max(1, Math.min(4, dxvkCompilerThreads));
        nativeSetenv("RE2_DXVK_COMPILER_THREADS", Integer.toString(dxvkCompilerThreads));
        boolean dxvkMobileTuning = (in != null && in.hasExtra("dxvk_mobile_tuning"))
                ? in.getBooleanExtra("dxvk_mobile_tuning", false)
                : prefs.getBoolean(Launcher.PREF_DXVK_MOBILE_TUNING, false);
        nativeSetenv("RE2_DXVK_MOBILE_TUNING", dxvkMobileTuning ? "1" : "0");
        int dxvkFrameLatency = (in != null && in.hasExtra("dxvk_frame_latency"))
                ? in.getIntExtra("dxvk_frame_latency", 2)
                : prefs.getInt(Launcher.PREF_DXVK_FRAME_LATENCY, 2);
        dxvkFrameLatency = Math.max(1, Math.min(4, dxvkFrameLatency));
        nativeSetenv("RE2_DXVK_FRAME_LATENCY", Integer.toString(dxvkFrameLatency));
        Log.i("RE3Recomp", "DXVK async pipeline compilation: " + (dxvkAsync ? "ON" : "OFF")
                + "; compiler threads=" + dxvkCompilerThreads + "; mobile tuning=" + (dxvkMobileTuning ? "ON" : "OFF")
                + "; max frame latency=" + dxvkFrameLatency);
        String presentMode = prefs.getString(Launcher.PREF_DXVK_PRESENT_MODE, "mailbox");
        String effectivePresentMode = presentMode != null ? presentMode : "auto";
        // DXVK 1.9.2 consumes the RE2_* name; the 2.6.9 backend consumes HP_*.
        // Keep both aliases synchronized so launcher diagnostics/settings reach the active backend.
        nativeSetenv("RE2_DXVK_PRESENT_MODE", effectivePresentMode);
        nativeSetenv("HP_DXVK_PRESENT_MODE", effectivePresentMode);
        boolean wsiTrace = prefs.getBoolean(Launcher.PREF_WSI_TRACE, false);
        nativeSetenv("RE2_WSI_TRACE", wsiTrace ? "1" : "0");
        nativeSetenv("HP_WSI_TRACE", wsiTrace ? "1" : "0");
        gpuProfile = "2.6.9".equals(dxvkBackend) && gpuProfile;
        nativeSetenv("RE2_GPU_PROFILE", gpuProfile ? "1" : "0");
        nativeSetenv("HP_GPU_TIMESTAMPS", gpuProfile ? "1" : "0");
        Log.i("RE3Recomp", "DXVK present mode: " + effectivePresentMode + "; WSI trace: " + (wsiTrace ? "ON" : "OFF")
                + "; GPU timestamps: " + (gpuProfile ? "ON" : "OFF")
                + "; backend env aliases synchronized");
        android.view.WindowManager.LayoutParams lp = getWindow().getAttributes();
        /* Most 120 Hz OLED panels reject 30 Hz and fall back to 120 Hz; request 60 Hz (exact 2x divider) for 30 FPS. */
        lp.preferredRefreshRate = (fpsCap <= 30) ? 60f : (float) fpsCap;
        getWindow().setAttributes(lp);

        /* Vulkan driver selection (Auto / Bundled Turnip / System / Custom .zip/.so) */
        File vkTmp = new File(getCacheDir(), "adrenotools");
        vkTmp.mkdirs();
        nativeSetenv("RE2_VK_TEMP_DIR", vkTmp.getAbsolutePath());
        // ShaderCacheManager configured a persistent, device/driver-scoped Mesa cache in getArguments().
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
        if (!"native".equals(resMode)) {
            int maxW = "540".equals(resMode) ? 960 : "900".equals(resMode) ? 1600 : "1080".equals(resMode) ? 1920 : 1280;
            DisplayMetrics dm = new DisplayMetrics();
            getWindowManager().getDefaultDisplay().getRealMetrics(dm);
            int w = Math.max(dm.widthPixels, dm.heightPixels), h = Math.min(dm.widthPixels, dm.heightPixels);
            if (w > maxW) {
                int sw = maxW, sh = Math.round((float) h * maxW / w / 4f) * 4;
                Log.i("RE3Recomp", "render surface " + sw + "x" + sh + " (display " + w + "x" + h + ")");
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
