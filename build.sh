#!/bin/sh
# One-command Dual-Mode Android APK build for Resident Evil 3 / Biohazard RE:3 (arm64-v8a):
#   Clean-Room Lazy JIT APK (default, zero game files needed):
#     ./build.sh --lazy
#   Self-Build ARM64 AOT APK (with automatic Lazy-JIT fallback, from your own PC DX11 non-RT copy):
#     ./build.sh --aot "/path/to/RESIDENT EVIL 3  BIOHAZARD RE2" [--caps 0|7] [--tso 3]
#     ./build.sh "/path/to/RESIDENT EVIL 3  BIOHAZARD RE2"
set -e
ROOT=$(cd "$(dirname "$0")" && pwd)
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
    -h|--help)
      echo "usage: ./build.sh [--lazy] | [--aot] <RE3 folder, ZIP, or re3.exe> [--caps 0|7] [--tso 3] [--limit N]"
      exit 0 ;;
    *)
      if [ -z "$GAME" ]; then
        MODE="aot"; GAME="$1"; shift
      else
        echo "unknown argument: $1" >&2; exit 2
      fi ;;
  esac
done

IMAGE=${RE2_DOCKER_IMAGE:-re2recomp-build:1}
if ! docker image inspect "$IMAGE" >/dev/null 2>&1; then
  echo "== building Docker image $IMAGE"
  docker build -t "$IMAGE" -f docker/Dockerfile docker
fi

if [ "$MODE" = "lazy" ]; then
  exec docker run --rm -v "$ROOT:/w" -w /w \
    -e JOBS="${JOBS:-}" \
    -e GRADLE_USER_HOME=/w/work/gradle-cache \
    -e FORCE="${FORCE:-}" \
    -e RE2_KEYSTORE="${RE2_KEYSTORE:-}" \
    -e RE2_KEYSTORE_PASSWORD="${RE2_KEYSTORE_PASSWORD:-}" \
    -e RE2_KEY_ALIAS="${RE2_KEY_ALIAS:-}" \
    -e RE2_KEY_PASSWORD="${RE2_KEY_PASSWORD:-}" \
    "$IMAGE" sh tools/build.sh --lazy
fi

[ -e "$GAME" ] || { echo "$GAME does not exist" >&2; exit 2; }
if [ -d "$GAME" ]; then
  MOUNT=$(cd "$GAME" && pwd)
  ARG=/game
else
  MOUNT=$(cd "$(dirname "$GAME")" && pwd)
  ARG="/game/$(basename "$GAME")"
fi

# shellcheck disable=SC2086
exec docker run --rm -v "$ROOT:/w" -v "$MOUNT:/game:ro" -w /w \
  -e JOBS="${JOBS:-}" \
    -e GRADLE_USER_HOME=/w/work/gradle-cache \
  -e FORCE="${FORCE:-}" \
  -e RE2_KEYSTORE="${RE2_KEYSTORE:-}" \
  -e RE2_KEYSTORE_PASSWORD="${RE2_KEYSTORE_PASSWORD:-}" \
  -e RE2_KEY_ALIAS="${RE2_KEY_ALIAS:-}" \
  -e RE2_KEY_PASSWORD="${RE2_KEY_PASSWORD:-}" \
  "$IMAGE" sh tools/build.sh --aot "$ARG" $EXTRA_AOT_ARGS
