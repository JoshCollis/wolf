# Optional VA SDR Main10 dependencies. The normal Wolf image remains unchanged.
FROM ghcr.io/games-on-whales/gstreamer:1.26.7@sha256:a3a417daa7d0e62b93b0c46ce93fea6dcfc0809d8c24a717e97a49845f153bc4

ENV TMPDIR=/home/josh/.hermes/cache/scratch
RUN mkdir -p "$TMPDIR" && dnf install -y \
    git gcc gcc-c++ meson ninja-build flex bison pkgconf-pkg-config \
    vulkan-loader-devel vulkan-headers glslc libva-devel libdrm-devel \
    wayland-devel wayland-protocols-devel libxkbcommon-devel libX11-devel \
    libxcb-devel libxkbcommon-x11-devel && dnf clean all

# GStreamer 1.28.9 (latest stable when this path was added). Only VA needs patching;
# do not apply gst-wayland-display's unrelated Vulkan encoder/HDR patch chain.
WORKDIR /build/gstreamer
RUN git init && git remote add origin https://github.com/GStreamer/gstreamer.git && \
    git fetch --depth 1 origin 3ced45da096032bdac8e0922faa492a079c3180e && git checkout --detach FETCH_HEAD
COPY docker/patches/gstreamer-va-hevc-color.patch /build/va-color.patch
RUN git apply /build/va-color.patch && \
    sed -i "1i if not get_option('doc').allowed()\n  subdir_done()\nendif" \
      subprojects/gst-plugins-bad/docs/meson.build && \
    meson setup build --prefix=/usr/local --libdir=lib64 \
      -Dauto_features=disabled -Dbase=enabled -Dbad=enabled -Dtools=enabled \
      -Dgood=disabled -Dugly=disabled -Dlibav=disabled -Dges=disabled \
      -Drtsp_server=disabled -Ddevtools=disabled -Dpython=disabled -Dsharp=disabled \
      -Dgst-plugins-base:app=enabled -Dgst-plugins-base:videotestsrc=enabled \
      -Dgst-plugins-base:videoconvertscale=enabled -Dgst-plugins-base:drm=enabled \
      -Dgst-plugins-bad:va=enabled -Dgst-plugins-bad:vulkan=enabled \
      -Dgst-plugins-bad:vulkan-video=disabled -Dgst-plugins-bad:videoparsers=enabled \
      -Ddoc=disabled -Dgtk_doc=disabled -Dintrospection=disabled \
      -Dexamples=disabled -Dtests=disabled -Dnls=disabled -Dgst-examples=disabled -Drs=disabled && \
    meson compile -C build -j 4 && meson install -C build && ldconfig
