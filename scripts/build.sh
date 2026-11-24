#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PROFILE="${1:-bench}"
IDF_IMAGE="${LYSEDGE_IDF_IMAGE:-espressif/idf:v5.5.3}"

case "$PROFILE" in
  bench)
    PROJECT_REL="firmware/bench"
    BUILD_DIR="build"
    SDK_DEFAULTS="sdkconfig.defaults"
    ;;
  tinyml_tflm_espnn)
    PROJECT_REL="firmware/tinyml_tflm"
    BUILD_DIR="build_espnn"
    SDK_DEFAULTS="sdkconfig.defaults;sdkconfig.espnn"
    ;;
  tinyml_tflm_ref)
    PROJECT_REL="firmware/tinyml_tflm"
    BUILD_DIR="build_ref"
    SDK_DEFAULTS="sdkconfig.defaults;sdkconfig.ref"
    ;;
  tinyml_espdl)
    PROJECT_REL="firmware/tinyml_espdl"
    BUILD_DIR="build"
    SDK_DEFAULTS="sdkconfig.defaults"
    ;;
  *)
    echo "Unknown profile: $PROFILE (expected: bench | tinyml_tflm_espnn | tinyml_tflm_ref | tinyml_espdl)" >&2
    exit 2
    ;;
esac

# Derive traceable PROJECT_VER from git commit SHA (<= 31 chars for esp_app_desc_t)
GIT_SHA="$(git -C "$ROOT_DIR" rev-parse --short=12 HEAD 2>/dev/null || echo unknown)"
if [[ -n "$(git -C "$ROOT_DIR" status --porcelain -- firmware scripts 2>/dev/null || true)" ]]; then
  PROJECT_VER="${GIT_SHA}-dirty"
else
  PROJECT_VER="${GIT_SHA}"
fi

echo "[build.sh] Profile=$PROFILE ProjectVer=$PROJECT_VER Image=$IDF_IMAGE Project=$PROJECT_REL BuildDir=$BUILD_DIR"

# Safety check: refuse to build if GPIO33-37 are referenced in project firmware source
if grep -rnE 'GPIO_NUM_(33|34|35|36|37)\b|1ULL\s*<<\s*(33|34|35|36|37)\b|gpio_(set_direction|set_level|reset_pin|config)\s*\([^)]*(33|34|35|36|37)' \
  "$ROOT_DIR/firmware" \
  --exclude='lysedge_safety.h' \
  --exclude-dir='build' --exclude-dir='build_*' --exclude-dir='managed_components' >/dev/null 2>&1; then
  echo "SAFETY VIOLATION: Forbidden GPIO33-37 reference found in firmware source!" >&2
  exit 1
fi

docker run --rm \
  -u "$(id -u):$(id -g)" \
  -e HOME=/tmp \
  -e IDF_COMPONENT_CACHE_PATH=/work/.idf_cache \
  -e LYSEDGE_SDK_DEFAULTS="$SDK_DEFAULTS" \
  -e LYSEDGE_BUILD_DIR="$BUILD_DIR" \
  -e LYSEDGE_PROJECT_VER="$PROJECT_VER" \
  -v "$ROOT_DIR:/work" \
  -w "/work/$PROJECT_REL" \
  "$IDF_IMAGE" \
  bash -lc '
    set -euo pipefail
    mkdir -p /work/.idf_cache
    idf.py --version
    xtensa-esp32s3-elf-gcc --version | head -n 1
    if [[ ! -f "$LYSEDGE_BUILD_DIR/build.ninja" || ! -f "$LYSEDGE_BUILD_DIR/sdkconfig" ]]; then
      rm -f sdkconfig "$LYSEDGE_BUILD_DIR/sdkconfig"
      idf.py -B "$LYSEDGE_BUILD_DIR" \
        -D "SDKCONFIG=$LYSEDGE_BUILD_DIR/sdkconfig" \
        -D "SDKCONFIG_DEFAULTS=$LYSEDGE_SDK_DEFAULTS" \
        -D "PROJECT_VER=$LYSEDGE_PROJECT_VER" \
        set-target esp32s3
    fi
    idf.py -B "$LYSEDGE_BUILD_DIR" \
      -D "SDKCONFIG=$LYSEDGE_BUILD_DIR/sdkconfig" \
      -D "SDKCONFIG_DEFAULTS=$LYSEDGE_SDK_DEFAULTS" \
      -D "PROJECT_VER=$LYSEDGE_PROJECT_VER" \
      build
  '
