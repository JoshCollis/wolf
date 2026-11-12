#pragma once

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
inline constexpr auto SDR10_VIDEO_PARAMS = "capssetter caps=\"video/x-raw,colorimetry=2:3:7:1\"";

bool is_sdr10_bitstream(std::string_view annex_b);
std::string sdr10_probe_consumer(const std::string &source, const std::string &encoder);
std::optional<Sdr10Pipeline> probe_sdr10(const std::string &render_node,
                                         const std::string &encoder_name,
                                         const std::string &encoder_pipeline,
                                         const std::string &source_template);

} // namespace state
