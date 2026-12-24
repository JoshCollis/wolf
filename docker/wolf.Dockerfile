ARG BASE_IMAGE=ghcr.io/games-on-whales/gstreamer:1.28.4
########################################################
FROM $BASE_IMAGE AS wolf-build-env

# Override together with BASE_IMAGE for the optional SDR Main10 build.
ARG GST_WAYLAND_COMMIT=bad0b4d
ARG GST_INTERPIPE_REV=0c454917cb3cf4f2b2f2729f5f72a4dee072c7c9
ARG BUILD_JOBS=4
ARG CCACHE_ID=wolf
ENV CARGO_BUILD_JOBS=$BUILD_JOBS

# Wolf build dependencies (mesa-vulkan-drivers excluded: the mesa packages
# recommend the stock Vulkan ICDs as a weak dependency, which file-conflict
# with mesa-vulkan-drivers-freeworld from the gpu-drivers base image)
RUN dnf install -y --exclude=mesa-vulkan-drivers \
    curl \
    ca-certificates \
    ninja-build \
    meson \
    make \
    cmake \
    pkg-config \
    ccache \
    git \
    clang \
    gcc-c++ \
    glibc-static \
    libstdc++-static \
    boost-devel boost-static \
    wayland-devel libinput-devel libxkbcommon-devel mesa-libgbm-devel \
    libcurl-devel \
    openssl-devel \
    libevdev-devel \
    pulseaudio-libs-devel \
    libunwind-devel \
    systemd-devel \
    libdrm-devel \
    pciutils-devel \
    glib2-devel mesa-libEGL-devel mesa-libGLES-devel libglvnd-devel \
    vulkan-headers \
    && dnf clean all

# The official GStreamer base contains an interpipe revision with a caps
# lifetime race during listener removal. Rebuild only that pinned plugin with
# the reviewed downstream patch against the base's exact GStreamer libraries.
COPY docker/patches/gst-interpipe-caps-lock.patch /tmp/wolf-interpipe-caps-lock.patch
RUN <<_GST_INTERPIPE
    #!/bin/bash
    set -euo pipefail
    export PKG_CONFIG_PATH=/usr/local/lib64/pkgconfig:/usr/local/lib/pkgconfig
    cd /tmp
    git init wolf-gst-interpipe
    cd wolf-gst-interpipe
    git fetch --depth 1 https://github.com/games-on-whales/gst-interpipe.git "$GST_INTERPIPE_REV"
    git checkout FETCH_HEAD
    test "$(git rev-parse HEAD)" = "$GST_INTERPIPE_REV"
    git apply --check /tmp/wolf-interpipe-caps-lock.patch
    git apply /tmp/wolf-interpipe-caps-lock.patch
    meson setup build --buildtype=release -Denable-gtk-doc=false --prefix=/usr/local --libdir=lib64
    meson compile -C build -j "$BUILD_JOBS"
    cp build/gst/interpipe/libgstinterpipe.so /tmp/wolf-libgstinterpipe.so
_GST_INTERPIPE

## Install Rust in order to build our custom compositor
RUN curl --proto '=https' --tlsv1.2 -sSf https://sh.rustup.rs | sh -s -- -y
ENV PATH="$HOME/.cargo/bin:${PATH}"

ARG RUST_VERSION=1.96.0
ENV RUST_VERSION=$RUST_VERSION
RUN rustup install $RUST_VERSION && rustup default $RUST_VERSION

WORKDIR /tmp/
RUN <<_GST_WAYLAND_DISPLAY
    #!/bin/bash
    set -e

    git clone https://github.com/games-on-whales/gst-wayland-display
    cd gst-wayland-display
    git checkout "$GST_WAYLAND_COMMIT"
    # Pinned because it can cause issues when RUST_VERSION isn't the absolute latest
    cargo install cargo-c@0.10.23 --locked
    # Keep explicit CUDA support for the plugin and its core crate.
    cargo cinstall --locked -p gst-plugin-wayland-display --features=cuda,wayland-display-core/cuda \
      --prefix=/usr/local/lib/x86_64-linux-gnu/ --libdir=/usr/local/lib/x86_64-linux-gnu/gstreamer-1.0
_GST_WAYLAND_DISPLAY

FROM wolf-build-env AS wolf-builder
COPY . /wolf/
WORKDIR /wolf

ENV CCACHE_DIR=/cache/ccache
# The Makefile is the single source of truth for build/test commands (shared
# with CI and the Nix devShell). Image-specific knobs only: static link,
# no test suite, statically linked Boost and a clang-only warning suppression.
RUN --mount=type=cache,id=${CCACHE_ID},target=/cache/ccache \
    make build BUILD_DIR=/cache/cmake-build NINJA="ninja -j $BUILD_JOBS" \
      SHARED=OFF TESTING=OFF \
      FAKE_UDEV_STATIC=ON \
      CXX_FLAGS="-Wno-missing-template-arg-list-after-template-kw" \
      CMAKE_ARGS="-DBoost_USE_STATIC_LIBS=ON" && \
    ninja -j "$BUILD_JOBS" -C /cache/cmake-build gstdmabufisolate && \
    # We have to copy out the built executables because this will only be available inside the buildkit cache
    cp /cache/cmake-build/src/moonlight-server/wolf /wolf/wolf && \
    cp /cache/cmake-build/src/fake-udev/fake-udev /wolf/fake-udev

########################################################
FROM $BASE_IMAGE AS runner

# Preserve the legacy Intel VA driver even when the published GStreamer base
# predates the corresponding gpu-drivers recipe. Use the existing RPM Fusion
# repository and avoid pulling in unrelated Mesa weak dependencies.
RUN dnf install -y --setopt=install_weak_deps=False --exclude=mesa-vulkan-drivers \
    libva-intel-driver && dnf clean all

# Wolf runtime dependencies
RUN dnf install -y \
    ca-certificates \
    openssl-libs \
    libicu \
    libevdev \
    systemd-libs \
    libcurl \
    libdrm \
    pciutils-libs \
    libunwind \
    && dnf clean all

# gst-plugin-wayland runtime dependencies. The Vulkan ICDs (RADV/ANV with
# H.264/HEVC encode) come from mesa-vulkan-drivers-freeworld in the gpu-drivers
# base image; only the loader is needed here, and the stock drivers must stay
# excluded (weak dep of the mesa packages, conflicts with freeworld).
RUN dnf install -y --exclude=mesa-vulkan-drivers \
    libwayland-server libinput libxkbcommon mesa-libgbm \
    libglvnd mesa-libGL mesa-libEGL mesa-libGLES xorg-x11-server-Xwayland hwdata \
    vulkan-loader \
    && dnf clean all

# Embedded PulseAudio: Wolf runs its own PulseAudio server inside this container
# (supervised by supervisord, see startup.sh + supervisord.conf) so audio is
# available as soon as Wolf boots, without the legacy external "WolfPulseAudio"
# sidecar container and its startup race. pulseaudio-utils ships pactl, handy for debugging audio from inside the container.
# --allowerasing: Fedora ships PipeWire by default and base-app:fedora has
# pipewire-pulseaudio installed, which conflicts with the real pulseaudio
# server package; erase it in favor of PulseAudio proper.
RUN dnf install -y --allowerasing \
    pulseaudio pulseaudio-utils supervisor \
    && dnf clean all

COPY docker/supervisord.conf /etc/supervisord.conf

# The custom gstreamer plugins (meson) install to /usr/local/lib64, while
# gst-wayland-display (cargo cinstall) lands in the Debian-style multiarch
# libdir; both are on GST_PLUGIN_PATH. The ld.so.conf entry for
# /usr/local/lib64 comes from the gstreamer base image.
ENV GST_PLUGIN_PATH=/usr/local/lib64/gstreamer-1.0:/usr/local/lib/x86_64-linux-gnu/gstreamer-1.0
# Copying out our custom compositor from the build stage
COPY --from=wolf-builder /usr/local/lib/x86_64-linux-gnu/gstreamer-1.0/* /usr/local/lib/x86_64-linux-gnu/gstreamer-1.0/
COPY --from=wolf-build-env /tmp/wolf-libgstinterpipe.so /usr/local/lib64/gstreamer-1.0/libgstinterpipe.so
# Rebuild the loader cache now that the compositor libs are in place
RUN ldconfig

# Bundle the exact libicu the builder linked wolf against, so a builder/runner
# layer-cache skew can't produce a wolf binary that can't resolve its own
# libicuuc soname at runtime.
COPY --from=wolf-builder /usr/lib64/libicu*.so.* /usr/lib64/

WORKDIR /wolf

ENV WOLF_CFG_FOLDER=/etc/wolf/cfg
# Pre-create it so Wolf can write its default config on first boot, before
# any volume is mounted over /etc/wolf
RUN mkdir -p $WOLF_CFG_FOLDER

COPY --from=wolf-builder /wolf/wolf /wolf/wolf
COPY --from=wolf-builder /wolf/fake-udev /wolf/fake-udev
COPY --from=wolf-builder /cache/cmake-build/src/gst-dmabuf-isolate/libgstdmabufisolate.so /usr/local/lib64/gstreamer-1.0/
COPY src/gst-dmabuf-isolate/ /usr/share/wolf-build/dmabufisolate/
COPY scripts/sdr10-validate.py /usr/share/wolf-build/sdr10-validate.py
RUN sha256sum /wolf/wolf /wolf/fake-udev \
    /usr/local/lib64/gstreamer-1.0/libgstdmabufisolate.so \
    /usr/local/lib64/gstreamer-1.0/libgstinterpipe.so > /usr/share/wolf-build/SHA256SUMS

ENV GST_GL_API=gles2 \
    GST_GL_PLATFORM=egl \
    GST_GL_WINDOW=surfaceless \
    WOLF_USE_ZERO_COPY=TRUE \
    WOLF_LOG_LEVEL=INFO \
    WOLF_CFG_FILE=$WOLF_CFG_FOLDER/config.toml \
    WOLF_PRIVATE_KEY_FILE=$WOLF_CFG_FOLDER/key.pem \
    WOLF_PRIVATE_CERT_FILE=$WOLF_CFG_FOLDER/cert.pem \
    WOLF_PULSE_IMAGE=ghcr.io/games-on-whales/pulseaudio:fedora \
    WOLF_RENDER_NODE=/dev/dri/renderD128 \
    WOLF_STOP_CONTAINER_ON_EXIT=TRUE \
    WOLF_WAYLAND_SOCKET_WAIT_TIMEOUT_MS=5000 \
    WOLF_DOCKER_SOCKET=/var/run/docker.sock \
    WOLF_DEFAULT_RUN_UID=1000 \
    WOLF_DEFAULT_RUN_GID=1000 \
    RUST_BACKTRACE=full \
    RUST_LOG=WARN \
    HOST_APPS_STATE_FOLDER=/etc/wolf \
    GST_DEBUG=2 \
    PUID=0 \
    PGID=0 \
    UNAME="root"

# GStreamer's va plugin only registers encoders on allow-listed drivers (iHD, Mesa).
# This also exposes vah264enc on the legacy i965 driver (pre-Broadwell Intel iGPUs);
# the image ships no other VA driver that this affects.
ENV GST_VA_ALL_DRIVERS=1

# Setting up XDG_RUNTIME_DIR this will automatically create a volume when starting the container
VOLUME /run/user/wolf/
ENV XDG_RUNTIME_DIR=/run/user/wolf

# HTTPS
EXPOSE 47984/tcp
# HTTP
EXPOSE 47989/tcp
# Control
EXPOSE 47999/udp
# RTSP
EXPOSE 48010/tcp
# Video
EXPOSE 48100/udp
# Audio
EXPOSE 48200/udp

LABEL org.opencontainers.image.source="https://github.com/games-on-whales/wolf/"
LABEL org.opencontainers.image.description="Wolf: stream virtual desktops and games in Docker (Fedora)"

# See GOW/base-app
COPY --chmod=777 docker/startup.sh /opt/gow/startup-app.sh
ENTRYPOINT ["/entrypoint.sh"]
