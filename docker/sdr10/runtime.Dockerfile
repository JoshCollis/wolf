# Incremental runtime-only update. Context: staged binaries, SHA256SUMS,
# provenance.json, and the byte-identical dmabufisolate/ source directory.
ARG RUNTIME_IMAGE=wolf-sdr10:2d220b5
FROM ${RUNTIME_IMAGE} AS runner
ARG SOURCE_REVISION
ENV TMPDIR=/home/josh/.hermes/cache/scratch
COPY wolf /wolf/wolf
COPY libgstdmabufisolate.so /usr/local/lib64/gstreamer-1.0/libgstdmabufisolate.so
COPY dmabufisolate/ /usr/share/wolf-build/dmabufisolate/
COPY SHA256SUMS provenance.json /usr/share/wolf-build/
RUN sha256sum -c /usr/share/wolf-build/SHA256SUMS && \
    cd /usr/share/wolf-build/dmabufisolate && sha256sum -c ACCEPTED-SOURCES.sha256
LABEL org.opencontainers.image.revision="${SOURCE_REVISION}" \
       org.opencontainers.image.version="${SOURCE_REVISION}-sdr10-cadence" \
       org.opencontainers.image.description="Wolf per-client cadence with SDR Main10 and DMABuf isolation; native GPU acceptance required"
