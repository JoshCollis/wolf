# Original cached-artifact runner packaging. Inputs/versions: README.md.
FROM wolf-sdr10-builder:local AS wolf-builder
COPY wolf fake-udev /wolf/

FROM wolf-sdr10-deps:1.28.9 AS runner
ENV TMPDIR=/home/josh/.hermes/cache/scratch
RUN dnf install -y \
    ca-certificates openssl-libs-4.0.3-1.fc45 libicu-78.3-9.fc45 libquadmath-16.2.1-3.fc45 \
    libevdev systemd-libs libcurl libdrm pciutils-libs libunwind \
    libwayland-server libinput libxkbcommon mesa-libgbm \
    libglvnd mesa-libGL mesa-libEGL mesa-libGLES xorg-x11-server-Xwayland hwdata \
    && dnf clean all
RUN dnf install -y --allowerasing pulseaudio pulseaudio-utils supervisor && dnf clean all

# Cached Wolf is dynamically linked to Boost, unlike the normal Docker build.
COPY --from=wolf-builder /usr/lib64/libboost_*.so.1.90.0 /usr/lib64/
COPY --from=wolf-builder /usr/share/licenses/boost-log/LICENSE_1_0.txt /usr/share/licenses/wolf-boost/LICENSE_1_0.txt
COPY --from=wolf-builder /usr/lib64/libicu*.so.* /usr/lib64/
COPY --from=wolf-builder /usr/local/lib/x86_64-linux-gnu/gstreamer-1.0/gstreamer-1.0/libgstwaylanddisplaysrc.so /usr/local/lib/x86_64-linux-gnu/gstreamer-1.0/libgstwaylanddisplaysrc.so
COPY --from=wolf-builder /wolf/wolf /wolf/wolf
COPY --from=wolf-builder /wolf/fake-udev /wolf/fake-udev
COPY docker/supervisord.conf /etc/supervisord.conf
COPY --chmod=777 docker/startup.sh /opt/gow/startup-app.sh
COPY SHA256SUMS provenance.json /usr/share/wolf-build/
RUN ldconfig && sha256sum -c /usr/share/wolf-build/SHA256SUMS && \
    rpm -qa | sort > /usr/share/wolf-build/runtime-rpms.txt

WORKDIR /wolf
ENV GST_PLUGIN_PATH=/usr/local/lib64/gstreamer-1.0:/usr/local/lib/x86_64-linux-gnu/gstreamer-1.0 \
    GSTREAMER_VERSION=1.28.9 \
    WOLF_CFG_FOLDER=/etc/wolf/cfg
RUN mkdir -p "$WOLF_CFG_FOLDER" "$TMPDIR"
ENV GST_GL_API=gles2 \
    GST_GL_PLATFORM=egl \
    GST_GL_WINDOW=surfaceless \
    WOLF_USE_ZERO_COPY=TRUE \
    WOLF_LOG_LEVEL=INFO \
    WOLF_CFG_FILE=/etc/wolf/cfg/config.toml \
    WOLF_PRIVATE_KEY_FILE=/etc/wolf/cfg/key.pem \
    WOLF_PRIVATE_CERT_FILE=/etc/wolf/cfg/cert.pem \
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
    UNAME=root
VOLUME /run/user/wolf/
ENV XDG_RUNTIME_DIR=/run/user/wolf
EXPOSE 47984/tcp 47989/tcp 47999/udp 48010/tcp 48100/udp 48200/udp
LABEL org.opencontainers.image.source="https://github.com/JoshCollis/wolf" \
      org.opencontainers.image.revision="cc93c11e0d1437397cf0da39a91ad69c55d9e01a" \
      org.opencontainers.image.version="cc93c11-sdr10" \
      org.opencontainers.image.description="Wolf SDR Main10 experimental runtime; native GPU acceptance pending" \
      dev.wolf.sdr10.gstreamer="1.28.9+upstream-va-color-profile-patch" \
      dev.wolf.sdr10.compositor="0121934ed54424aeaad19add818992058f993606"
ENTRYPOINT ["/entrypoint.sh"]
