# Cached SDR Main10 runtime packaging

For December's stable integration and the replacement of automatic startup
probing, see [acceptance.md](acceptance.md). The commands and startup references
below describe historical November packaging; they do not authorize deployment.

Linux amd64 only. This is packaging of previously built dependencies, not a new
dependency build, deployment, or publication. Set
`TMPDIR=/home/josh/.hermes/cache/scratch` for all build/test commands and containers.

## Frozen dependency inputs

- `wolf-sdr10-builder:local`:
  `sha256:69fe97ecb749c41a25aa4905f03503fbe959a7affd28164e73368751f0ead7d5`
- `wolf-sdr10-deps:1.28.9`:
  `sha256:8116055faa23cbae65b4b09dcc54f5fe4a434a3a58e59276d6bd44ae34f8156f`
- Original packaged `wolf-sdr10:cc93c11`:
  `sha256:3d75f8c83f261da38486e6b649318aa18a0d181603d53d128c33929da3342411`
- GStreamer 1.28.9 `3ced45da096032bdac8e0922faa492a079c3180e`, with only
  upstream VA colour/profile patch (Git blob `887a74710b3e60efbd3e19f84fe71705ac0d6ce2`).
- Compositor `0121934ed54424aeaad19add818992058f993606`, Rust 1.96.0, locked Cargo dependencies.
- Cached Wolf: Clang Release C++20, `BUILD_SHARED_LIBS=OFF`, dynamic Boost
  1.90.0-13.fc45. Exact Boost/ICU libraries are copied, OpenSSL 4.0.3-1.fc45,
  ICU 78.3-9.fc45 and libquadmath 16.2.1-3.fc45 are pinned by `base.Dockerfile`.
- Other packages are recorded in the original runtime's
  `/usr/share/wolf-build/runtime-rpms.txt`; rebuilding the base from mutable
  package repositories is not promised to reproduce its image ID.

`base.Dockerfile` preserves the original runner recipe from scratch (same
packaging, explanatory comments shortened). Its staged context contains
`wolf`, `fake-udev`, `docker/{startup.sh,supervisord.conf}`, `SHA256SUMS` with
absolute image paths, and `provenance.json`. The GStreamer base retains audio,
RTP, interpipe and codec plugins. The compositor's nested `.so` is flattened
into the advertised plugin root; Moonlight payloaders are built into Wolf.

## Incremental update (no dependency rebuild)

Use the existing `/work/build` compiler/dependency tree in the cached builder.
Reconfigure with the same Clang Release C++20 options, copy current source into
`/work/source`, then build only `wolf wolftests gstdmabufisolate` with Ninja.
For `[SDR10]` tests, prepend `/work/build/src/gst-dmabuf-isolate` to
`GST_PLUGIN_PATH`. No GPU is necessary for the construction regression.

Stage the resulting `src/moonlight-server/wolf` and
`src/gst-dmabuf-isolate/libgstdmabufisolate.so` in a new private context, plus
`src/gst-dmabuf-isolate/` as `dmabufisolate/`. Generate absolute-path
`SHA256SUMS` for those two binaries and the unchanged critical base artifacts;
record the source revision, base/builder image IDs, toolchain and dependency
provenance in `provenance.json`. Verify the base image ID above before building.

```sh
export TMPDIR=/home/josh/.hermes/cache/scratch
revision=$(git rev-parse HEAD)
docker build --target runner -f docker/sdr10/runtime.Dockerfile \
  --build-arg SOURCE_REVISION="$revision" \
  --build-arg RUNTIME_IMAGE=wolf-sdr10:2d220b5 \
  -t "wolf-sdr10:${revision:0:7}" "$context"
```

The incremental image inherits the exact base libraries, audio/startup config,
entrypoint and disabled-by-default SDR10 setting. It adds only Wolf, the plugin
and provenance/source receipts. Never silently label changed sources `cc93c11`.
Inspect baked source hashes and `gst-inspect-1.0 dmabufisolate` without the
external bind, plus `ldd` and the isolated startup fixture before handoff.

The deployed VA `video_params_zero_copy` prefix/suffix are not changed. New
SDR10 pipelines use their own single `dmabufisolate ! capssetter` segment,
including the startup probe. Preserve the legacy external bind/config for
rollback; only the deployment owner may remove the bind after verification.
GStreamer 1.28.9 produces a new isolation binary, not the historically accepted
1.26.7 artifact. Native VA/Vulkan/Moonlight and concurrent P010 acceptance remain
deployment gates; plugin discovery/startup alone cannot establish them.

## Cadence update

The incremental recipe now defaults to `wolf-sdr10:2d220b5`. Verify the exact
base ID on the build host and record it in provenance (locally loaded images
can have different IDs on different hosts). This retains native compositor,
VA dependencies, startup, and baked isolation rather than rebuilding them.

Persisted v7 configs do not inherit changed defaults. A separately approved
rollout must append `! videorate ! capsfilter caps=video/x-raw(ANY),framerate={fps}/1`
to the actual configured video source, before any existing isolator, without
changing other fields. Do not use drop-only or remove isolation. Main10's finite
startup probe needs both the `{fps}` formatter argument and forwarded producer
EOS, included in the corresponding source change.

Run `tests/gstreamer` CPU tests and native switching/decoded-output gates before
cutover. If native tests cause a VA context loss, VCN timeout, or GPU reset, stop
the rollout: an image build or container startup is not native acceptance. Keep
the old production image/config and record the blocker; do not reset the host,
GPU, Docker daemon, or unrelated services as a workaround.

## Beta integration (configuration v8)

Upstream beta adds Vulkan-first encoders and GStreamer 1.28.4, and migrates
existing v7 configurations to v8 (saving a `.v7.old` copy). The v8 default keeps
per-consumer cadence. Explicit `WOLF_SDR_10BIT=TRUE` excludes Vulkan candidates
so the opt-in VA path remains available, while ordinary sessions retain upstream
Vulkan selection. Old SDR10 runtime receipts cannot validate a new executable or
GStreamer stack; the Main10 capability stays off pending fresh native acceptance.
The historical 1.26.7/1.28.9 recipes above are retained as reference and must
not be treated as compatible beta images. Before deployment, separately back up
config and inspect the migration of any custom global GStreamer overrides.
