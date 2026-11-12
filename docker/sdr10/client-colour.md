# Captured CSC1 handshake compatibility

The failing ANNOUNCE was HEVC (`bitStreamFormat=1`), Main10
(`dynamicRangeMode=1`), `encoderCscMode=1`, 1920x1200, 4:2:0
(`chromaSamplingType=0`). This is REC601/full requested by Moonlight, not an
invalid colour-space encoding. Wolf's canonical output remains limited-range
BT.709 matrix/primaries and sRGB transfer (HEVC SPS/VUI **1/13/1**).

## Source-backed decision

Pinned Moonlight Qt revision: `67dbfddb20d447891977d22c0354f3641e130b0a`.
Its common-c submodule is `04053843c90c4268583f2496b997d54d59f03957`.

- [common-c `src/Limelight.h`, lines 22–30](https://github.com/moonlight-stream/moonlight-common-c/blob/04053843c90c4268583f2496b997d54d59f03957/src/Limelight.h#L22-L30)
  defines REC601=0, REC709=1, REC2020=2, limited=0, full=1.
  [`src/SdpGenerator.c`, lines 533–535](https://github.com/moonlight-stream/moonlight-common-c/blob/04053843c90c4268583f2496b997d54d59f03957/src/SdpGenerator.c#L533-L535)
  encodes `(colorSpace << 1) | colorRange`. CSC1 is therefore valid.
- [Qt `app/streaming/session.cpp`, lines 540–556](https://github.com/moonlight-stream/moonlight-qt/blob/67dbfddb20d447891977d22c0354f3641e130b0a/app/streaming/session.cpp#L540-L556)
  takes the requested values from the chosen decoder/renderer.
- [Qt `app/streaming/video/ffmpeg.cpp`, lines 1965–2030](https://github.com/moonlight-stream/moonlight-qt/blob/67dbfddb20d447891977d22c0354f3641e130b0a/app/streaming/video/ffmpeg.cpp#L1965-L2030)
  uses requested matrix/range only when decoded AVFrame fields are unspecified.
  Specified primaries/transfer also survive; Main10 alone does not force PQ.
- [Qt `ffmpeg-renderers/renderer.h`, lines 235–273](https://github.com/moonlight-stream/moonlight-qt/blob/67dbfddb20d447891977d22c0354f3641e130b0a/app/streaming/video/ffmpeg-renderers/renderer.h#L235-L273)
  defaults to requesting REC601/full, but prefers the AVFrame matrix/range.
  [EGL image export, lines 173–191](https://github.com/moonlight-stream/moonlight-qt/blob/67dbfddb20d447891977d22c0354f3641e130b0a/app/streaming/video/ffmpeg-renderers/eglimagefactory.cpp#L173-L191)
  uses those helpers for matrix/range hints; its VA composed-export path does
  likewise at lines 389–409.
  [SDL renderer, lines 395–409](https://github.com/moonlight-stream/moonlight-qt/blob/67dbfddb20d447891977d22c0354f3641e130b0a/app/streaming/video/ffmpeg-renderers/sdlvid.cpp#L395-L409)
  likewise selects BT709 conversion for the decoded BT709/limited frame.
- FFmpeg n8.0 revision `140fd653aed8cad774f991ba083e2d01e86420c7`:
  [`libavcodec/hevc/hevcdec.c`, lines 348–361](https://github.com/FFmpeg/FFmpeg/blob/140fd653aed8cad774f991ba083e2d01e86420c7/libavcodec/hevc/hevcdec.c#L348-L361)
  exports range, primaries, transfer and matrix from SPS/VUI into AVCodecContext;
  [`libavcodec/decode.c`, lines 560–567](https://github.com/FFmpeg/FFmpeg/blob/140fd653aed8cad774f991ba083e2d01e86420c7/libavcodec/decode.c#L560-L567)
  propagates these into unspecified AVFrame fields.

Thus the captured CSC1 is a requested preference/fallback, not the final
interpretation when truthful VUI reaches the shared/EGL/SDL rendering path.
Accept CSC1 as well as the existing CSC2 and normalize Main10 VideoSession
fields to actual BT709/limited output. Do not change pixels, SPS, HDR signalling,
8-bit negotiation, or the isolation workaround merely to match that preference.

## Bounded acceptance

This is not an assertion that every Moonlight renderer/decoder obeys VUI.
At the inspected Qt revision, [Vulkan `plvk.cpp`, lines 748–752](https://github.com/moonlight-stream/moonlight-qt/blob/67dbfddb20d447891977d22c0354f3641e130b0a/app/streaming/video/ffmpeg-renderers/plvk.cpp#L748-L752)
forces full levels despite its AV1-specific comment. It requests CSC3 via
lines 1333–1343, not the captured CSC1. Keep other CSC preferences rejected;
do not extend this fix into a renderer/vendor matrix or claim that separate
path is safe. Undefined CSC6, unsupported codecs/chroma and absent probed
Main10 pipelines still reject. The parent owns actual client/GPU replay.

The focused regression replays the captured fields and canonical CSC2, checks
normalized session colour/dimensions, and parses the unchanged Main10 SPS
fixture for truthful 1/13/1 limited SDR signalling. It separately preserves
8-bit CSC1 fields and verifies rejection of undefined CSC6.
