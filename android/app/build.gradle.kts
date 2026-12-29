plugins { id("com.android.application") }

android {
    namespace = "ch.plum.re2recomp"
    compileSdk = 35
    ndkVersion = "27.3.13750724"
    buildToolsVersion = "35.0.0"
    defaultConfig {
        applicationId = "ch.plum.re3recomp"
        minSdk = 29
        targetSdk = 35
        versionCode = 15
        versionName = "0.3.5"
        ndk { abiFilters += "arm64-v8a" }
        val isLazy = System.getenv("RE2_LAZY_JIT") != "0"
        buildConfigField("boolean", "LAZY_JIT", isLazy.toString())
    }
    buildFeatures {
        buildConfig = true
        prefab = true
    }
    packaging {
        jniLibs {
            useLegacyPackaging = true
            /* Preserve patchelf-patched .dynstr PT_LOAD alignment on prebuilt Turnip;
             * AGP's llvm-strip shifts .dynstr offset and breaks dlopen on Android 15/16. */
            keepDebugSymbols += "**/libvulkan_turnip.so"
        }
    }
    androidResources {
        noCompress += "bin"
    }
    val ks = System.getenv("RE2_KEYSTORE")
    signingConfigs {
        if (ks != null) create("own") {
            storeFile = file(ks)
            storePassword = System.getenv("RE2_KEYSTORE_PASSWORD")
            keyAlias = System.getenv("RE2_KEY_ALIAS")
            keyPassword = System.getenv("RE2_KEY_PASSWORD")
        }
    }
    buildTypes {
        getByName("debug") { isDebuggable = true }
        getByName("release") {
            isMinifyEnabled = false
            signingConfig = signingConfigs.getByName(if (ks != null) "own" else "debug")
        }
    }
    externalNativeBuild {
        cmake {
            // AGP initializes Prefab and supplies game-activity's generated
            // CMake package path; the standalone native build does not.
            path = file("../native/gameactivity/CMakeLists.txt")
            version = "3.31.6"
        }
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
}


dependencies {
    // Native host migration: GameActivity owns the Android native app lifecycle/input.
    implementation("androidx.games:games-activity:4.0.0")
    // GameActivity exposes AndroidX Core window-insets types in its Java API.
    implementation("androidx.core:core:1.15.0")
    // GameActivity 4.0.0 extends AppCompatActivity; include its base class explicitly.
    implementation("androidx.appcompat:appcompat:1.7.0")
    // Oboe is intentionally deferred: its Prefab binary requires shared STL,
    // while the existing native runtime is built with static STL. Add it back
    // together with the coordinated STL migration when the audio backend moves.
}
