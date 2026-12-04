#!/bin/bash
set -euo pipefail
ulimit -c 0
: "${TMPDIR:?Set the dedicated task TMPDIR}"
export CCACHE_DIR=/work/ccache
export XDG_RUNTIME_DIR=/work/runtime
export HOST_APPS_STATE_FOLDER=/work/state
export GST_PLUGIN_PATH=/work/build/src/gst-dmabuf-isolate:/usr/local/lib64/gstreamer-1.0:/usr/local/lib/x86_64-linux-gnu/gstreamer-1.0
export RUST_LOG=warn
export WOLF_SKIP_WAYLAND_SOCKET_WAIT=TRUE
mkdir -p "$TMPDIR" "$XDG_RUNTIME_DIR" "$HOST_APPS_STATE_FOLDER" /work/source
chmod 700 "$XDG_RUNTIME_DIR"
cp -a /source/. /work/source/
cmake -S /work/source -B /work/build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_C_COMPILER=clang \
  -DCMAKE_CXX_STANDARD=20 -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
  -DCMAKE_POSITION_INDEPENDENT_CODE="${WOLF_BUILD_SHARED:-OFF}" \
  -DBUILD_SHARED_LIBS="${WOLF_BUILD_SHARED:-OFF}" -DADD_STACKTRACE_INFO=OFF -DFETCHCONTENT_FULLY_DISCONNECTED=ON \
  -DTEST_DOCKER=OFF -DTEST_NVIDIA=OFF -DTEST_VIRTUAL_INPUT=OFF \
  -DTEST_UHID=OFF -DTEST_RUST_WAYLAND=OFF -DTEST_EXCEPTIONS=OFF
ninja -C /work/build -j 2 wolf wolftests fake-udev gstdmabufisolate
cd /work/build/tests
timeout 90 ./wolftests '[SDR10]'
WOLF_SDR_10BIT=TRUE WOLF_SDR10_RECEIPT=/no/receipt timeout 30 ./wolftests 'LocalState load TOML'
timeout 180 ./wolftests
cmake -S /work/source/tests/gstreamer -B /work/cadence -G Ninja
cmake --build /work/cadence
ctest --test-dir /work/cadence --output-on-failure
