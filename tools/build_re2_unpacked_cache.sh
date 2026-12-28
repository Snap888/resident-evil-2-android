#!/usr/bin/env bash
set -euo pipefail

usage() {
  echo "Usage: $0 --source GAME_DIR [--cache CACHE_DIR] [--force]"
  echo "Example: $0 --source '/mnt/sdcard/Download/RESIDENT EVIL 2' --cache '$HOME/re2-native-cache/unpacked'"
}
SOURCE=""
CACHE="$HOME/re2-native-cache/unpacked"
FORCE=0
while (($#)); do
  case "$1" in
    --source) SOURCE="${2:?missing source}"; shift 2 ;;
    --cache) CACHE="${2:?missing cache}"; shift 2 ;;
    --force) FORCE=1; shift ;;
    -h|--help) usage; exit 0 ;;
    *) echo "Unknown argument: $1" >&2; usage; exit 2 ;;
  esac
done
[[ -n "$SOURCE" ]] || { usage; exit 2; }
[[ -d "$SOURCE" ]] || { echo "Game directory not found: $SOURCE" >&2; exit 2; }
[[ -f "$SOURCE/re_chunk_000.pak" ]] || { echo "re_chunk_000.pak not found in game root" >&2; exit 2; }
command -v dotnet >/dev/null || { echo ".NET 8 SDK/runtime is required (dotnet)." >&2; exit 3; }
command -v curl >/dev/null || { echo "curl is required." >&2; exit 3; }

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
LIST_DIR="${XDG_CACHE_HOME:-$HOME/.cache}/re2-pak-lists"
LIST="$LIST_DIR/RE2_STM_Release.list"
mkdir -p "$LIST_DIR" "$CACHE"
if [[ ! -s "$LIST" ]]; then
  echo "Downloading RE2 path/hash dictionary (not game data)..."
  curl -fL --retry 3 "https://raw.githubusercontent.com/Ekey/REE.PAK.Tool/main/Projects/RE2_STM_Release.list" -o "$LIST.tmp"
  mv "$LIST.tmp" "$LIST"
fi

ARGS=(--game "$SOURCE" --cache "$CACHE" --list "$LIST")
(( FORCE )) && ARGS+=(--force)
echo "Source PAK files will be read in place. No PAK archive copies are created."
dotnet run --configuration Release --project "$ROOT/tools/re2-unpacked-cache/re2-unpacked-cache.csproj" -- "${ARGS[@]}"
