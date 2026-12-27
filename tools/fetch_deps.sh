#!/bin/sh
# Fetch the pinned third-party sources used by the build into third_party/ (never committed):
#   - dxvk-native (zlib, Direct3D 11 -> Vulkan) at tag native-1.9.2b
#   - SDL 3.2.12 (zlib, Android window/input/gamepad/audio)
#   - libadrenotools (BSD-2-Clause, custom Vulkan driver loader)
#   - Mesa Turnip v26.0.0-R8 GMEM (MIT, Adreno 6xx/7xx Vulkan driver)
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
TP=$ROOT/third_party

DXVK_REPO=https://github.com/Joshua-Ashton/dxvk-native.git
DXVK_TAG=native-1.9.2b

mkdir -p "$TP/dl"
cd "$TP"
# GitHub/raw endpoints can transiently return 5xx/429 during CI. Retry transient
# network failures before failing the build; keep pinned sources and checks unchanged.
get() {
  [ -s "$2" ] || curl -fSL --retry 6 --retry-all-errors --retry-delay 2 --retry-max-time 180 -o "$2" "$1"
}

if [ ! -d dxvk-native/.git ]; then
  git clone -q --depth 1 --branch "$DXVK_TAG" "$DXVK_REPO" dxvk-native
  echo "dxvk-native $DXVK_TAG"
fi

DXVK_GPLALL_REPO=https://github.com/Digger1955/dxvk-all.git
DXVK_GPLALL_COMMIT=e9a8af02fa6412a4cd30d7abb7cc8c99c3c228b4
if [ ! -d dxvk-gplall/.git ]; then
  git clone -q --no-checkout "$DXVK_GPLALL_REPO" dxvk-gplall
fi
# Always normalize existing Termux/CI checkouts to the exact same source revision.
git -C dxvk-gplall remote set-url origin "$DXVK_GPLALL_REPO"
git -C dxvk-gplall fetch -q --depth 1 origin "$DXVK_GPLALL_COMMIT"
git -C dxvk-gplall checkout -q --detach "$DXVK_GPLALL_COMMIT"
# DXVK's DirectX/Vulkan/SPIR-V headers are git submodules, not part of the main clone.
git -C dxvk-gplall submodule update --init --recursive --depth 1
echo "dxvk-all GPLALL-master-2.6.9 @ $DXVK_GPLALL_COMMIT"
[ -f dxvk-gplall/include/native/directx/d3dcommon.h ] || {
  echo "ERROR: DXVK-GPLALL DirectX-Headers submodule is missing (d3dcommon.h)" >&2
  exit 1
}

[ -d SDL3-3.2.12 ] || {
  get https://github.com/libsdl-org/SDL/releases/download/release-3.2.12/SDL3-3.2.12.tar.gz dl/SDL3-3.2.12.tar.gz
  tar xzf dl/SDL3-3.2.12.tar.gz
}

if [ ! -d libadrenotools/.git ]; then
  echo "fetch libadrenotools"
  git clone -q --depth 1 --recursive https://github.com/bylaws/libadrenotools.git libadrenotools
fi

if [ ! -f turnip/libvulkan_turnip.so ]; then
  echo "fetch Mesa Turnip v26.0.0-R8 GMEM"
  mkdir -p turnip
  TMPZIP=$(mktemp /tmp/turnip.XXXXXX.zip)
  if curl -fsSL -o "$TMPZIP" "https://github.com/K11MCH1/AdrenoToolsDrivers/releases/download/v26.0.0-rc08/Turnip_v26.0.0_R8_Gmem.zip"; then
    python3 -c 'import zipfile, sys; z=zipfile.ZipFile(sys.argv[1]); n=[x for x in z.namelist() if x.endswith(".so")][0]; open(sys.argv[2],"wb").write(z.read(n))' "$TMPZIP" turnip/libvulkan_turnip.so
  else
    echo "warning: could not fetch Turnip ZIP; building without bundled Turnip"
  fi
  rm -f "$TMPZIP"
fi

if [ ! -f stb/stb_vorbis.c ]; then
  echo "fetch stb_vorbis.c"
  mkdir -p stb
  get https://raw.githubusercontent.com/nothings/stb/master/stb_vorbis.c stb/stb_vorbis.c
fi

echo "third_party ready"
