#!/usr/bin/env bash
set -Eeuo pipefail

# One-shot bootstrap + full PAK archive mirror builder for Termux Ubuntu ARM64.
# Default game path requested by the user:
#   /storage/13C1-8869/Download/RESIDENT EVIL 2
#
# Usage:
#   bash setup_re2_native_cache.sh
#   bash setup_re2_native_cache.sh --verify-only
#   bash setup_re2_native_cache.sh --source "/other/game/path" --cache "$HOME/re2-cache/offline"

REPO_URL="https://github.com/Snap888/resident-evil-2-android.git"
BRANCH="feature/re2-native-resource-cache"
DEFAULT_SOURCE="/storage/13C1-8869/Download/RESIDENT EVIL 2"
SOURCE="$DEFAULT_SOURCE"
WORKDIR="${HOME}/resident-evil-2-android-native-cache"
CACHE="${HOME}/re2-native-cache/offline"
VERIFY_ONLY=0
FORCE_CLONE=0
CHUNK_MIB=8

usage() {
  cat <<'EOF'
RE2 Native PAK Cache - Termux / Ubuntu ARM64

Usage:
  bash setup_re2_native_cache.sh [options]

Options:
  --source DIR       Game directory (default: /storage/13C1-8869/Download/RESIDENT EVIL 2)
  --cache DIR        Cache output directory (default: ~/re2-native-cache/offline)
  --workdir DIR      Git checkout directory (default: ~/resident-evil-2-android-native-cache)
  --verify-only      Download/update branch and verify an existing cache; do not copy
  --force-clone      Delete and re-clone the checkout directory
  --chunk-mib N      Copy/hash chunk size in MiB (default: 8)
  -h, --help         Show help

The cache contains byte-identical .pak archive mirrors and manifest.json.
It does not decode individual textures/meshes or compile shaders.
EOF
}

while (($#)); do
  case "$1" in
    --source) SOURCE="${2:?missing --source value}"; shift 2 ;;
    --cache) CACHE="${2:?missing --cache value}"; shift 2 ;;
    --workdir) WORKDIR="${2:?missing --workdir value}"; shift 2 ;;
    --verify-only) VERIFY_ONLY=1; shift ;;
    --force-clone) FORCE_CLONE=1; shift ;;
    --chunk-mib) CHUNK_MIB="${2:?missing --chunk-mib value}"; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "Unknown option: $1" >&2; usage >&2; exit 2 ;;
  esac
done

[[ "$CHUNK_MIB" =~ ^[1-9][0-9]*$ ]] || { echo "Invalid --chunk-mib value" >&2; exit 2; }

echo "============================================================"
echo " RE2 Native PAK Cache bootstrap"
echo " Branch: $BRANCH"
echo " Game:   $SOURCE"
echo " Cache:  $CACHE"
echo "============================================================"

# This script is intended to run inside Ubuntu in Termux (proot).
if ! grep -qiE 'ubuntu|debian' /etc/os-release 2>/dev/null; then
  echo "WARNING: this does not look like Ubuntu/Debian. Continuing if required tools exist."
fi

install_packages() {
  local missing=()
  command -v git >/dev/null 2>&1 || missing+=(git)
  command -v python3 >/dev/null 2>&1 || missing+=(python3)
  if (("${#missing[@]}")); then
    if command -v apt-get >/dev/null 2>&1; then
      echo "Installing required packages: ${missing[*]}"
      if [[ "$(id -u)" -eq 0 ]]; then
        apt-get update
        DEBIAN_FRONTEND=noninteractive apt-get install -y "${missing[@]}" ca-certificates
      elif command -v sudo >/dev/null 2>&1; then
        sudo apt-get update
        sudo DEBIAN_FRONTEND=noninteractive apt-get install -y "${missing[@]}" ca-certificates
      else
        echo "Cannot install packages: run inside Ubuntu as root or install git and python3 manually." >&2
        exit 1
      fi
    else
      echo "Missing required tools: ${missing[*]}. Install them first." >&2
      exit 1
    fi
  fi
}
install_packages

if [[ ! -d "$SOURCE" ]]; then
  echo "Game directory not found: $SOURCE" >&2
  echo "Check Android storage permission and run 'termux-setup-storage' in Termux." >&2
  echo "Then verify the path is visible inside Ubuntu: ls -la \"$SOURCE\"" >&2
  exit 1
fi

# Make sure the selected game folder really contains PAK archives before downloading.
if ! find "$SOURCE" -type f -iname '*.pak' -print -quit 2>/dev/null | grep -q .; then
  echo "No .pak files found under: $SOURCE" >&2
  echo "The folder may be one level above/below the actual game data, or SD access is denied." >&2
  exit 1
fi

mkdir -p "$(dirname "$WORKDIR")"
if [[ -e "$WORKDIR/.git" ]]; then
  if ((FORCE_CLONE)); then
    rm -rf "$WORKDIR"
  else
    echo "[1/5] Updating existing Git checkout..."
    git -C "$WORKDIR" fetch --depth=1 origin "$BRANCH"
    git -C "$WORKDIR" checkout -B "$BRANCH" FETCH_HEAD
  fi
fi

if [[ ! -e "$WORKDIR/.git" ]]; then
  if [[ -e "$WORKDIR" ]]; then
    echo "Workdir exists but is not a Git checkout: $WORKDIR" >&2
    echo "Use --force-clone to replace it." >&2
    exit 1
  fi
  echo "[1/5] Downloading GitHub branch..."
  git clone --depth 1 --single-branch --branch "$BRANCH" "$REPO_URL" "$WORKDIR"
fi

echo "[2/5] Confirming branch and cache builder..."
git -C "$WORKDIR" rev-parse --abbrev-ref HEAD
BUILDER="$WORKDIR/tools/build_re2_pak_cache.sh"
if [[ ! -f "$BUILDER" ]]; then
  echo "Expected builder not found in downloaded branch: $BUILDER" >&2
  exit 1
fi
chmod +x "$BUILDER"

echo "[3/5] Checking storage capacity..."
python3 - "$SOURCE" "$CACHE" "$VERIFY_ONLY" <<'PY'
import os, sys
from pathlib import Path
src, dst, verify = Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3] == "1"
files = [p for p in src.rglob("*") if p.is_file() and p.suffix.lower() == ".pak"]
total = sum(p.stat().st_size for p in files)
print(f"PAK archives found: {len(files)}")
print(f"Total archive size: {total / (1024**3):.2f} GiB")
if not verify:
    parent = dst
    while not parent.exists() and parent != parent.parent:
        parent = parent.parent
    free = os.statvfs(parent).f_bavail * os.statvfs(parent).f_frsize
    print(f"Free space at cache destination: {free / (1024**3):.2f} GiB")
    if free < total + 512 * 1024**2:
        raise SystemExit("Not enough free space for a safe cache build (need archive total + 512 MiB).")
PY

echo "[4/5] Building/verifying PAK archive cache..."
if ((VERIFY_ONLY)); then
  "$BUILDER" --source "$SOURCE" --cache "$CACHE" --verify-only
else
  "$BUILDER" --source "$SOURCE" --cache "$CACHE"
fi

echo "[5/5] Final cache summary..."
python3 - "$CACHE/manifest.json" <<'PY'
import json, sys
from pathlib import Path
p = Path(sys.argv[1])
if not p.is_file():
    raise SystemExit(f"Manifest not found: {p}")
m = json.loads(p.read_text())
print(f"Manifest: {p}")
print(f"Format:   {m.get('format')}")
print(f"Archives: {m.get('archive_count')}")
print(f"Size:     {m.get('total_bytes', 0) / (1024**3):.2f} GiB")
print("Cache build completed.")
PY

cat <<EOF

DONE.

Offline cache directory:
  $CACHE

Expected Android runtime location:
  <w64_userdir>/pak_disk_cache/offline/

Copy the ENTIRE 'offline' directory into that app-private location.
Do not remove or rename the original .pak archives yet.

IMPORTANT:
- This script downloads the selected GitHub branch and builds a verified,
  byte-identical mirror of every .pak found under the game directory.
- It does not yet create decoded texture/mesh/audio caches.
- It does not prove that every RE Engine file API works with originals absent.
- Keep original archives until a runtime build has passed no-originals tests.
EOF
