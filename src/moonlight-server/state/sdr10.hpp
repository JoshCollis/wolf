#pragma once

#include <gst/gst.h>
#include <optional>
#include <string>
#include <string_view>

namespace state {

struct Sdr10Pipeline {
  std::string producer_caps;
  std::string encoder;
};

// The upstream converter preserves desktop sRGB code values, using BT.709
// primaries/matrix and limited range. Retag the transfer, not the pixel values.
// This new per-consumer path replaces, rather than extends, configured VA
// video_params. Keep its isolator here so sessions and the probe use exactly one.
// The VA encoder's picture cleanup needs a VA-owned allocator/display, not the
// isolator's generic DMABuf wrappers. Materialize P010 in GPU VAMemory via VPP.
inline constexpr auto SDR10_VIDEO_PARAMS =
    "dmabufisolate ! capssetter caps=\"video/x-raw,colorimetry=2:3:7:1\" ! vapostproc ! "
    "video/x-raw(memory:VAMemory),format=P010_10LE,colorimetry=2:3:7:1";

// More than the live HEVC ref-frames=1 reconstruction pool (1 + 3 scratch).
// One SPS sample cannot expose the generic-DMABuf picture cleanup leak.
inline constexpr unsigned SDR10_PROBE_FRAMES = 12;

bool is_sdr10_bitstream(std::string_view annex_b);
bool sdr10_probe_samples(GstElement *sink);
std::string sdr10_probe_consumer(const std::string &source, const std::string &encoder);
std::optional<Sdr10Pipeline> probe_sdr10(const std::string &render_node,
                                         const std::string &encoder_name,
                                         const std::string &encoder_pipeline,
                                         const std::string &source_template);

} // namespace state
