# Isolated DMABuf input needs a VA-owned encoder boundary

Historical November evidence below. December's candidate retains this boundary
but replaces startup probing with explicit offline encode/decode receipts:
see [acceptance.md](acceptance.md). The later Gill VCN timeout is unresolved;
these older passes are not acceptance of the new source/image.

## Native evidence (parent, Gill, serial isolated fixtures)

All runs used the same Main10 encoder/profile, SDR caps and 120 requested frames:

| Input path | Resolution | Result |
| --- | --- | --- |
| Compositor P010 → isolation → direct encoder | 1280×720 | Reconstruction-picture failure at about 0.11 s |
| Compositor P010 → isolation → direct encoder | 1920×1200 | Same failure |
| System-memory P010 → encoder | 1920×1200 | EOS, 2.285 s |
| Compositor P010 → direct encoder, isolation omitted **only as control** | 1920×1200 | EOS, 2.039 s; repeated invalid VABufferID warnings |
| Compositor P010 → isolation → VPP → P010 VAMemory → encoder | 1920×1200 | EOS, 2.043 s; no reconstruction failure |

Private evidence: `wolf-sdr10-deploy/{compositor720,system1200,no-isolator-control,vpp-isolated}.log`.
No Moonlight or interpipe was needed to reproduce. This is not a CSC/client,
resolution limit or unsupported-Main10 diagnosis. The tested AMD P010 modifier
`0x0200000020801b04` imports through VPP; no linear-modifier toggle is required.

## Exact selected source

GStreamer `3ced45da096032bdac8e0922faa492a079c3180e` (1.28.9), under
`subprojects/gst-plugins-bad/`. Installed VA plugin SHA-256:
`0d96e7b95b4b69eed83c8ceeebf5b74032614ec7ddda68d8d82ee31f727b0b3f`.
The existing colour/profile patch changes HEVC VUI construction and Main10
`general_profile_idc` only; it does not modify allocator/picture/pool ownership.

- `sys/va/gstvabase.c:98–133`: successful DMABuf import attaches a VA surface
  and returns the **same input buffer**, retaining its original allocator.
- `gst-libs/gst/va/gstvaallocator.c:2053–2064,2110–2122,2274–2286`:
  `gst_va_buffer_peek_display()` looks up the allocator's display; generic
  GstDmaBufAllocator is not GstVaDmabufAllocator/GstVaAllocator, so returns NULL,
  despite successful imported-surface qdata (`2078–2094`). The reviewed isolator
  deliberately makes independent generic DMABuf wrappers.
- `sys/va/gstvaencoder.c:1075–1077,1248–1260`: picture cleanup looks up the
  display through **raw_buffer**. NULL returns before releasing raw/reconstruction
  buffers, coded buffer, parameter array and picture. A non-NULL but different
  source display can instead destroy encoder VABufferIDs on the wrong display,
  explaining the no-isolator control's warnings; removing isolation is not a fix.
- `sys/va/gstvah265enc.c:4529–4533,4651–4658`: live ref-frames=1 uses four
  reconstruction surfaces (one reference plus three scratch).
  `gstvaencoder.c:1202–1213` acquires with DONTWAIT and reports the observed
  failure when the pool cannot return another surface. The cleanup leak explains
  both reconstruction exhaustion and retained compositor slots.
- `sys/va/gstvabasetransform.c:698` creates the VPP VA allocator;
  `gst-libs/gst/va/gstvautils.c:128–141` queries downstream display context first;
  `sys/va/gstvavpp.c:868–895` imports the input, processes source/destination VA
  surfaces with `gst_va_filter_process()`, and releases the imported buffer.
  The encoder can then use the VA-owned display/allocator boundary rather than
  trying to clean up a generic DMABuf as an encoder-owned picture.

## Narrow correction and acceptance

Keep the reviewed isolator unchanged. In the shared SDR10 session/probe params,
append `vapostproc ! video/x-raw(memory:VAMemory),format=P010_10LE,colorimetry=2:3:7:1`
after capssetter. This is a GPU VPP/surface-copy boundary, not CPU download,
8-bit fallback, new shader, global isolation removal or a GStreamer rebuild.
BT.709 matrix/primaries, limited range and sRGB transfer remain explicit.

Startup now requires **12 encoded outputs plus a truthful SDR SPS**, bounded by
one five-second pull deadline, rather than accepting the first SPS. Twelve
exceeds the observed four-surface live pool; early EOS/failure is rejected.
CPU regressions check that one/four SPS buffers then EOS fail, continued output
without valid SDR SPS fails, and continued output with valid SDR SPS passes.
These are sample-collection unit fixtures, not decoded/native GPU evidence.

Startup remains a short 720p sanity gate, **not** proof of sustained operation
at client dimensions. Final acceptance requires the parent to verify native
120-frame interpipe output at 1920×1200 with truthful actual SPS, then actual
client playback. Existing config, exact-file plugin bind and user state remain
untouched by this source change.
