# Incremental runtime-only update. Context: staged binaries, validator,
# SHA256SUMS, provenance.json, and reviewed dmabufisolate/ source directory.
ARG RUNTIME_IMAGE=wolf-sdr10:2d220b5
FROM ${RUNTIME_IMAGE} AS runner
ARG SOURCE_REVISION
ENV TMPDIR=/home/josh/.hermes/cache/scratch/wolf-december.TIWd1SWE/wolf-tmp \
    GST_VA_ALL_DRIVERS=1
COPY wolf /wolf/wolf
COPY fake-udev /wolf/fake-udev
COPY sdr10-validate.py /usr/share/wolf-build/sdr10-validate.py
COPY libgstdmabufisolate.so /usr/local/lib64/gstreamer-1.0/libgstdmabufisolate.so
COPY dmabufisolate/ /usr/share/wolf-build/dmabufisolate/
COPY SHA256SUMS provenance.json /usr/share/wolf-build/
# Carry stable's legacy Intel fix too. The manifest below rejects a package
# transaction that unexpectedly changes any frozen critical dependency.
RUN mkdir -p "$TMPDIR" && \
    dnf install -y --setopt=install_weak_deps=False libva-intel-driver && dnf clean all && \
    sha256sum -c /usr/share/wolf-build/SHA256SUMS && \
    cd /usr/share/wolf-build/dmabufisolate && sha256sum -c ACCEPTED-SOURCES.sha256 && \
    rpm -qa | sort > /usr/share/wolf-build/runtime-rpms.txt
LABEL org.opencontainers.image.revision="${SOURCE_REVISION}" \
       org.opencontainers.image.version="v2026.12-custom-main10" \
       org.opencontainers.image.description="Wolf v2026.12 plus complete customizations; offline-gated SDR Main10; native acceptance required"
