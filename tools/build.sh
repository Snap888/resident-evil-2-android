#!/bin/sh
# One-shot Dual-Mode Android APK build for Resident Evil 3 / Biohazard RE:3 (arm64-v8a):
#   tools/build.sh --lazy                                  -> out/ResidentEvil3-Android-Lazy-<ver>.apk
#   tools/build.sh --aot <game dir | ZIP | re3.exe> [opts] -> out/ResidentEvil3-Android-AOT-<ver>.apk
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

MODE="lazy"
GAME=""
EXTRA_AOT_ARGS=""
while [ $# -gt 0 ]; do
  case "$1" in
    --lazy)
      MODE="lazy"; shift ;;
    --aot)
      MODE="aot"; GAME=${2:?--aot requires a path to your RE3 folder, ZIP, or re3.exe}; shift 2 ;;
    --caps|--tso|--limit|--jobs)
      EXTRA_AOT_ARGS="$EXTRA_AOT_ARGS $1 ${2:?$1 requires a value}"; shift 2 ;;
    *)
      if [ -z "$GAME" ]; then
        MODE="aot"; GAME="$1"; shift
      else
        echo "unknown argument: $1" >&2; exit 2
      fi ;;
  esac
done

SDK=${ANDROID_SDK:-/sdk}
[ -d "$SDK/ndk/27.3.13750724" ] || { echo "ANDROID_SDK ($SDK) has no ndk/27.3.13750724"; exit 1; }
NDK="$SDK/ndk/27.3.13750724"
BT="$SDK/build-tools/35.0.0"
NM="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-nm"
READELF="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-readelf"
JOBS=${JOBS:-$(nproc)}

AOT_ASSETS="$ROOT/android/app/src/main/assets/aot"
STAGE="$ROOT/work/aot-stage"
cleanup() { rm -rf "$AOT_ASSETS" "$STAGE"; }
trap cleanup EXIT
rm -rf "$AOT_ASSETS" "$STAGE"

echo "== 1/7 third-party sources"
sh tools/fetch_deps.sh

echo "== 2/7 build clean-room Cranelift ARM64 JIT (libre2jit.a)"
export CARGO_HOME="${CARGO_HOME:-$ROOT/work/cargo}"
export CC_aarch64_linux_android="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android29-clang"
export AR_aarch64_linux_android="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-ar"
export CARGO_TARGET_AARCH64_LINUX_ANDROID_LINKER="$CC_aarch64_linux_android"
if [ ! -f jit/target/aarch64-linux-android/release/libre2jit.a ] || [ -n "$FORCE" ]; then
  (cd jit && cargo build --release --target aarch64-linux-android --lib)
fi

if [ "$MODE" = "aot" ]; then
  echo "== 2b/7 precompile re3.exe -> aarch64-linux-android AOT bundle ($JOBS threads)"
  mkdir -p "$AOT_ASSETS" "$STAGE"
  EXE_PATH=$(python3 - "$GAME" "$STAGE" <<'PYEOF'
import os, shutil, sys, zipfile
src, stage = sys.argv[1], sys.argv[2]
if os.path.isdir(src):
    for root, _, files in os.walk(src):
        if os.path.relpath(root, src).count(os.sep) > 2:
            continue
        for f in files:
            if f.lower() == "re3.exe":
                print(os.path.join(root, f))
                sys.exit(0)
    sys.exit(f"re3.exe not found in {src}")
elif os.path.isfile(src) and zipfile.is_zipfile(src):
    with zipfile.ZipFile(src) as z:
        for m in z.infolist():
            if os.path.basename(m.filename.replace("\\", "/")).lower() == "re3.exe":
                out = os.path.join(stage, "re3.exe")
                with z.open(m) as i, open(out, "wb") as o:
                    shutil.copyfileobj(i, o)
                print(out)
                sys.exit(0)
    sys.exit(f"re3.exe not found inside ZIP {src}")
elif os.path.isfile(src):
    print(src)
else:
    sys.exit(f"{src}: expected a game folder, ZIP archive, or re3.exe")
PYEOF
  )
  (cd jit && cargo build --release --bin aot_compile)
  # shellcheck disable=SC2086
  ./jit/target/release/aot_compile "$EXE_PATH" "$AOT_ASSETS" --jobs "$JOBS" $EXTRA_AOT_ARGS
  ls -lh "$AOT_ASSETS"
fi

echo "== 3/7 prepare DXVK Native D3D11 & compile built-in Vulkan shaders"
SRC=build/dxvk-src
if [ ! -f "$SRC/PREPARE_SHA256" ] || [ "$(cat "$SRC/PREPARE_SHA256")" != "$(sha256sum gfx/dxvk/prepare.py | cut -d' ' -f1)" ]; then
  git config --global --add safe.directory '*' 2>/dev/null || true
  python3 gfx/dxvk/prepare.py third_party/dxvk-native "$SRC"
fi
SHADERS_SHA=$(sha256sum gfx/dxvk/shaders.py | cut -d' ' -f1)
if [ ! -f "$SRC/generated/SHADERS_SHA256" ] || [ "$(cat "$SRC/generated/SHADERS_SHA256")" != "$SHADERS_SHA" ]; then
  python3 gfx/dxvk/shaders.py "$SRC"
fi

SRC269=build/dxvk-269
PREP269_SHA=$(sha256sum gfx/dxvk/prepare_269.py | cut -d ' ' -f1)
if [ ! -f "$SRC269/PREPARE_269_SHA256" ] || [ "$(cat "$SRC269/PREPARE_269_SHA256")" != "$PREP269_SHA" ]; then
  python3 gfx/dxvk/prepare_269.py third_party/dxvk-gplall "$SRC269"
fi

echo "== 4/7 compile native Android libraries (arm64-v8a, 16-KiB aligned)"
W64_LAZY_JIT=1 sh tools/build_android_so.sh

echo "== 5/7 verify clean-room ELF invariants (0 lifted symbols, 16-KiB PT_LOAD)"
LIFTED=$("$NM" -D android/app/src/main/jniLibs/arm64-v8a/libmain.so 2>/dev/null | grep -cE " sub_14[0-9a-f]{6}" || true)
[ "$LIFTED" = "0" ] || { echo "ERROR: lifted symbols found in libmain.so ($LIFTED)"; exit 1; }
"$READELF" -lW android/app/src/main/jniLibs/arm64-v8a/libmain.so | grep LOAD
echo "Clean-room ELF check PASS (0 lifted symbols)"

echo "== 6/7 generate procedural launcher icons"
if [ ! -f android/app/src/main/res/mipmap-xxxhdpi/ic_launcher.png ] || [ ! -f docs/icon_512.png ] || [ -n "$FORCE" ]; then
  python3 tools/make_icon.py android/app/src/main/res
fi

echo "== 7/7 build, 16-KiB zipalign & v2+v3 sign APK (no v4 .idsig)"
if [ -z "$RE2_KEYSTORE" ]; then
  KS="$ROOT/work/release.keystore"
  mkdir -p "$ROOT/work"
  if [ ! -f "$KS" ]; then
    keytool -genkeypair -v -keystore "$KS" -storepass android -keypass android \
      -alias re2recomp -keyalg RSA -keysize 2048 -validity 10000 \
      -dname "CN=RE2RecompAndroid, O=LocalBuild" >/dev/null 2>&1
  fi
  export RE2_KEYSTORE="$KS" RE2_KEYSTORE_PASSWORD=android RE2_KEY_ALIAS=re2recomp RE2_KEY_PASSWORD=android
fi
export RE2_LAZY_JIT=1
echo "sdk.dir=$SDK" > android/local.properties
(cd android && sh ./gradlew -q --no-daemon assembleRelease)
VER=$(grep -o 'versionName = "[^"]*"' android/app/build.gradle.kts | cut -d'"' -f2)
mkdir -p out
RAW="android/app/build/outputs/apk/release/app-release.apk"
ALIGNED="$ROOT/work/re2-aligned.apk"
if [ "$MODE" = "aot" ]; then
  OUT="out/ResidentEvil3-Android-AOT-$VER.apk"
else
  OUT="out/ResidentEvil3-Android-Lazy-$VER.apk"
fi
"$BT/zipalign" -f -P 16 4 "$RAW" "$ALIGNED"
"$BT/apksigner" sign --ks "$RE2_KEYSTORE" --ks-pass "pass:$RE2_KEYSTORE_PASSWORD" \
  --ks-key-alias "$RE2_KEY_ALIAS" --key-pass "pass:$RE2_KEY_PASSWORD" \
  --v2-signing-enabled true --v3-signing-enabled true --v4-signing-enabled false \
  --out "$OUT" "$ALIGNED"
rm -f "$OUT.idsig" "$ALIGNED"
"$BT/zipalign" -c -P 16 4 "$OUT"
"$BT/apksigner" verify --verbose "$OUT" | grep -E "Verifies|Verified using"
(cd out && sha256sum "$(basename "$OUT")" > SHA256SUMS.txt)
ls -lh "$OUT"
cat out/SHA256SUMS.txt
echo "done."
