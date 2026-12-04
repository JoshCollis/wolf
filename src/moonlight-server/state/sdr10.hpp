#pragma once

#include <gst/gst.h>
#include <optional>
#include <string>
#include <string_view>

namespace state {

struct Sdr10Pipeline {
  std::string producer_caps;
  std::string encoder;
  std::string video_params;
};

// Local operator-owned evidence, not a remote-client assertion. Startup never
// creates this receipt or touches the native encoder to obtain it.
struct Sdr10Request {
  std::string render_node;
  std::string encoder_name;
  std::string encoder_pipeline;
  std::string source;
  std::string postproc;
};

struct Sdr10Receipt {
  int schema = 0;
  std::string status;
  std::string request_sha256;
  std::string runtime_sha256;
  std::string producer_caps;
  unsigned encoded_frames = 0;
  unsigned decoded_frames = 0;
  std::string bitstream_sha256;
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
bool sdr10_probe_samples(GstElement *sink, const std::string &capture = "");
std::string sdr10_video_params(const std::string &postproc);
std::string
sdr10_probe_consumer(const std::string &source, const std::string &encoder, const std::string &postproc = "vapostproc");
std::string sdr10_request_hash(const Sdr10Request &request);
std::string sdr10_runtime_hash(const Sdr10Request &request);
bool valid_sdr10_receipt(const Sdr10Receipt &receipt, const std::string &request_hash, const std::string &runtime_hash);
std::optional<Sdr10Pipeline> load_sdr10_receipt(const std::string &path, const Sdr10Request &request);
void export_sdr10_request(const std::string &config, const std::string &output);
int sdr10_probe_worker(const std::string &request, const std::string &result, const std::string &capture);
std::optional<Sdr10Pipeline> probe_sdr10(const std::string &render_node,
                                         const std::string &encoder_name,
                                         const std::string &encoder_pipeline,
                                         const std::string &source_template,
                                         const std::string &postproc = "vapostproc",
                                         const std::string &capture = "");

} // namespace state
