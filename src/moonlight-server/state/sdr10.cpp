#include <state/sdr10.hpp>

#include <core/gstreamer.hpp>
#include <gst/app/gstappsink.h>
#ifdef WOLF_HAS_CODECPARSERS
#define GST_USE_UNSTABLE_API
#include <gst/codecparsers/gsth265parser.h>
#endif
#include <algorithm>
#include <crypto/crypto.hpp>
#include <filesystem>
#include <fstream>
#include <helpers/utils.hpp>
#include <memory>
#include <regex>
#include <rfl/json.hpp>
#include <sstream>
#ifdef __linux__
#include <sys/stat.h>
#include <sys/sysmacros.h>
#endif

namespace state {

bool is_sdr10_bitstream(std::string_view annex_b) {
#ifdef WOLF_HAS_CODECPARSERS
  std::unique_ptr<GstH265Parser, decltype(&gst_h265_parser_free)> parser(gst_h265_parser_new(), gst_h265_parser_free);
  guint offset = 0;
  while (offset < annex_b.size()) {
    GstH265NalUnit nalu{};
    auto result = gst_h265_parser_identify_nalu(parser.get(),
                                                reinterpret_cast<const guint8 *>(annex_b.data()),
                                                offset,
                                                annex_b.size(),
                                                &nalu);
    if (result != GST_H265_PARSER_OK && result != GST_H265_PARSER_NO_NAL_END) {
      return false;
    }
    if (nalu.type == GST_H265_NAL_SPS) {
      GstH265SPS sps{};
      if (gst_h265_parser_parse_sps(parser.get(), &nalu, &sps, TRUE) != GST_H265_PARSER_OK) {
        return false;
      }
      const auto &vui = sps.vui_params;
      return sps.profile_tier_level.profile_idc == 2 && sps.chroma_format_idc == 1 && sps.bit_depth_luma_minus8 == 2 &&
             sps.bit_depth_chroma_minus8 == 2 && sps.vui_parameters_present_flag &&
             vui.video_signal_type_present_flag && vui.colour_description_present_flag && !vui.video_full_range_flag &&
             vui.colour_primaries == 1 && vui.transfer_characteristics == 13 && vui.matrix_coefficients == 1;
    }
    if (gst_h265_parser_parse_nal(parser.get(), &nalu) != GST_H265_PARSER_OK) {
      return false;
    }
    offset = nalu.offset + nalu.size;
  }
#endif
  return false;
}

bool sdr10_probe_samples(GstElement *sink, const std::string &capture) {
  if (!sink || !GST_IS_APP_SINK(sink)) {
    return false;
  }
  const auto deadline = gst_util_get_timestamp() + 5 * GST_SECOND;
  bool valid_sps = false;
  std::ofstream output;
  if (!capture.empty()) {
    output.open(capture, std::ios::binary | std::ios::trunc);
    if (!output) {
      return false;
    }
  }
  for (unsigned frame = 0; frame < SDR10_PROBE_FRAMES; ++frame) {
    const auto now = gst_util_get_timestamp();
    auto sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), deadline > now ? deadline - now : 0);
    if (!sample) {
      return false;
    }
    auto buffer = gst_sample_get_buffer(sample);
    GstMapInfo map{};
    if (!buffer || !gst_buffer_map(buffer, &map, GST_MAP_READ)) {
      gst_sample_unref(sample);
      return false;
    }
    valid_sps |= is_sdr10_bitstream({reinterpret_cast<const char *>(map.data), map.size});
    if (output.is_open()) {
      output.write(reinterpret_cast<const char *>(map.data), map.size);
    }
    const bool nonempty = map.size > 0;
    gst_buffer_unmap(buffer, &map);
    gst_sample_unref(sample);
    if (!nonempty) {
      return false;
    }
  }
  return valid_sps && (!output.is_open() || static_cast<bool>(output));
}

std::string sdr10_video_params(const std::string &postproc) {
  return std::regex_replace(SDR10_VIDEO_PARAMS, std::regex(R"(\bvapostproc\b)"), postproc);
}

std::string sdr10_probe_consumer(const std::string &source, const std::string &encoder, const std::string &postproc) {
  // Encoder templates can already end in shorthand caps; adjacent shorthand
  // capsfilters are not valid gst_parse_launch grammar.
  return fmt::format("{} ! {} ! {} ! capsfilter caps=\"video/x-h265,alignment=au\" ! "
                     "appsink name=sdr10_probe sync=false max-buffers=12 wait-on-eos=false",
                     source,
                     sdr10_video_params(postproc),
                     encoder);
}

std::optional<Sdr10Pipeline> probe_sdr10(const std::string &render_node,
                                         const std::string &encoder_name,
                                         const std::string &encoder_pipeline,
                                         const std::string &source_template,
                                         const std::string &postproc,
                                         const std::string &capture) {
  using wolf::core::gstreamer::gst_element_ptr;
  auto formats = wolf::core::gstreamer::get_dma_caps(encoder_name);
  auto converter_formats = wolf::core::gstreamer::get_dma_caps(postproc);
  // The unchanged 8-bit pipelines must also be able to import this producer.
  std::erase_if(formats, [&](const auto &format) {
    return !format.starts_with("P010") ||
           std::find(converter_formats.begin(), converter_formats.end(), format) == converter_formats.end();
  });
  auto encoder = encoder_pipeline;
  auto profile = encoder.find("profile=main,");
  if (formats.empty() || profile == std::string::npos) {
    logs::log(logs::warning, "[SDR10] No VA P010 caps or compatible HEVC Main pipeline; keeping 8-bit capabilities");
    return std::nullopt;
  }
  encoder.replace(profile, std::string("profile=main").size(), "profile=main-10");
  auto caps = fmt::format("video/x-raw(memory:DMABuf),format=DMA_DRM,drm-format={{{}}}", utils::join(formats, ","));
  std::string probe_encoder;
  std::string probe_source;
  try {
    probe_encoder = fmt::format(fmt::runtime(encoder),
                                fmt::arg("bitrate", 5000),
                                fmt::arg("vbv_buffer_size", 167),
                                fmt::arg("slices_per_frame", 1),
                                fmt::arg("width", 1280),
                                fmt::arg("height", 720),
                                fmt::arg("fps", 30));
    probe_source = fmt::format(fmt::runtime(source_template),
                               "wolf_sdr10_probe",
                               fmt::arg("session_id", "wolf_sdr10_probe"),
                               fmt::arg("fps", 30));
  } catch (const fmt::format_error &error) {
    logs::log(logs::warning, "[SDR10] Unsupported encoder template: {}", error.what());
    return std::nullopt;
  }
  // Unlike live producers, this finite probe must flush videorate's held frame.
  auto producer_text = fmt::format(
      "waylanddisplaysrc name=sdr10_source render-node=\"{}\" hdr=false dynamic-hdr=false num-buffers={} ! "
      "{},width=1280,height=720,framerate=30/1 ! "
      "interpipesink name=wolf_sdr10_probe_video sync=true async=false max-buffers=1 forward-eos=true",
      render_node,
      SDR10_PROBE_FRAMES,
      caps);
  GError *error = nullptr;
  gst_element_ptr producer(gst_parse_launch(producer_text.c_str(), &error), gst_object_unref);
  if (error) {
    logs::log(logs::warning, "[SDR10] Probe source could not be constructed: {}", error->message);
    g_error_free(error);
    return std::nullopt;
  }
  // Use the same interpipe boundary as a session, not just a directly linked encoder.
  auto consumer_text = sdr10_probe_consumer(probe_source, probe_encoder, postproc);
  gst_element_ptr pipeline(gst_parse_launch(consumer_text.c_str(), &error), gst_object_unref);
  if (error) {
    logs::log(logs::warning, "[SDR10] Probe could not be constructed: {}", error->message);
    g_error_free(error);
    return std::nullopt;
  }
  if (!pipeline || !producer || !GST_IS_PIPELINE(pipeline.get()) || !GST_IS_PIPELINE(producer.get())) {
    return std::nullopt;
  }
  // Retain errors through NULL teardown so cleanup cannot turn an error into a
  // successful worker result by flushing its bus.
  gst_pipeline_set_auto_flush_bus(GST_PIPELINE(pipeline.get()), FALSE);
  gst_pipeline_set_auto_flush_bus(GST_PIPELINE(producer.get()), FALSE);
  gst_element_ptr sink(gst_bin_get_by_name(GST_BIN(pipeline.get()), "sdr10_probe"), gst_object_unref);
  gst_element_ptr source(gst_bin_get_by_name(GST_BIN(producer.get()), "sdr10_source"), gst_object_unref);
  bool valid = false;
  if (gst_element_set_state(pipeline.get(), GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE &&
      gst_element_set_state(producer.get(), GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE) {
    valid = sdr10_probe_samples(sink.get(), capture);
  }
  // Remember the actual working modifier, not just a template's P010 claim.
  if (valid) {
    auto pad = gst_element_get_static_pad(source.get(), "src");
    auto negotiated = gst_pad_get_current_caps(pad);
    if (negotiated) {
      auto drm_format = gst_structure_get_string(gst_caps_get_structure(negotiated, 0), "drm-format");
      valid = drm_format && std::string_view(drm_format).starts_with("P010");
      if (valid) {
        caps = fmt::format("video/x-raw(memory:DMABuf),format=DMA_DRM,drm-format={}", drm_format);
      }
      gst_caps_unref(negotiated);
    } else {
      valid = false;
    }
    gst_object_unref(pad);
  }
  // These calls are synchronous and can hang in the driver. This function is
  // offline-only: the external supervisor's process deadline includes cleanup.
  const auto consumer_stop = gst_element_set_state(pipeline.get(), GST_STATE_NULL);
  const auto producer_stop = gst_element_set_state(producer.get(), GST_STATE_NULL);
  valid = valid && consumer_stop == GST_STATE_CHANGE_SUCCESS && producer_stop == GST_STATE_CHANGE_SUCCESS;
  for (auto element : {pipeline.get(), producer.get()}) {
    auto bus = gst_element_get_bus(element);
    auto message = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
    if (message) {
      valid = false;
      gst_message_unref(message);
    }
    gst_object_unref(bus);
  }
  if (!valid) {
    logs::log(logs::warning, "[SDR10] Source/VA Main10/SDR VUI probe failed; keeping 8-bit capabilities");
    return std::nullopt;
  }
  logs::log(logs::info,
            "[SDR10] Verified {} encoded outputs and SDR SPS on {} ({})",
            SDR10_PROBE_FRAMES,
            render_node,
            caps);
  return Sdr10Pipeline{.producer_caps = caps, .encoder = encoder, .video_params = sdr10_video_params(postproc)};
}

std::string sdr10_request_hash(const Sdr10Request &request) {
  return crypto::sha256(rfl::json::write(request));
}

static std::string read_small(const std::filesystem::path &path) {
  std::ifstream input(path);
  if (!input) {
    throw std::runtime_error("Missing SDR10 identity input: " + path.string());
  }
  return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

static std::string file_hash(const std::filesystem::path &path) {
  if (!std::filesystem::is_regular_file(path)) {
    throw std::runtime_error("Not a regular SDR10 identity file: " + path.string());
  }
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    throw std::runtime_error("Unreadable SDR10 identity file: " + path.string());
  }
  std::unique_ptr<GChecksum, decltype(&g_checksum_free)> sum(g_checksum_new(G_CHECKSUM_SHA256), g_checksum_free);
  char block[65536];
  while (input.read(block, sizeof(block)) || input.gcount()) {
    g_checksum_update(sum.get(), reinterpret_cast<const guchar *>(block), input.gcount());
  }
  if (!input.eof()) {
    throw std::runtime_error("SDR10 identity read failed");
  }
  return g_checksum_get_string(sum.get());
}

std::string sdr10_runtime_hash(const Sdr10Request &request) {
#ifdef __linux__
  // No VA allocation, compositor, Gst state changes or encoded frames here.
  // Boot-scoped evidence intentionally expires across host reboot.
  struct stat device {};
  if (stat(request.render_node.c_str(), &device) || !S_ISCHR(device.st_mode)) {
    throw std::runtime_error("SDR10 requires a real render device");
  }
  const auto sys = std::filesystem::path("/sys/dev/char") /
                   fmt::format("{}:{}", major(device.st_rdev), minor(device.st_rdev)) / "device";
  std::string identity = read_small("/proc/sys/kernel/random/boot_id") + read_small("/proc/sys/kernel/osrelease") +
                         std::filesystem::canonical(sys).string() + read_small(sys / "vendor") +
                         read_small(sys / "device") + read_small(sys / "revision") + file_hash("/proc/self/exe");
  // Immutable candidate image's dependency manifest, plus the actual plugins
  // and host-injected VA drivers. A receipt is not portable to another image.
  const auto manifest = read_small("/usr/share/wolf-build/SHA256SUMS");
  identity += crypto::sha256(manifest);
  std::istringstream lines(manifest);
  std::string line;
  while (std::getline(lines, line)) {
    if (line.size() < 68 || line.substr(64, 2) != "  " || line[66] != '/') {
      throw std::runtime_error("Invalid candidate dependency manifest");
    }
    const auto actual = file_hash(line.substr(66));
    if (actual != line.substr(0, 64)) {
      throw std::runtime_error("Candidate artifact no longer matches dependency manifest");
    }
    identity += actual;
  }
  for (const auto &name : {request.encoder_name,
                           request.postproc,
                           std::string("waylanddisplaysrc"),
                           std::string("interpipesrc"),
                           std::string("dmabufisolate"),
                           std::string("capssetter"),
                           std::string("videorate")}) {
    auto factory = gst_element_factory_find(name.c_str());
    if (!factory) {
      throw std::runtime_error("Missing SDR10 factory: " + name);
    }
    auto plugin = gst_plugin_feature_get_plugin(GST_PLUGIN_FEATURE(factory));
    const auto filename = plugin ? gst_plugin_get_filename(plugin) : nullptr;
    std::string path = filename ? filename : "";
    if (plugin) {
      gst_object_unref(plugin);
    }
    gst_object_unref(factory);
    identity += file_hash(path);
  }
  for (const auto &key : {"LIBVA_DRIVER_NAME",
                          "LIBVA_DRIVERS_PATH",
                          "MESA_LOADER_DRIVER_OVERRIDE",
                          "GST_VA_ALL_DRIVERS",
                          "GST_PLUGIN_PATH",
                          "GST_PLUGIN_SYSTEM_PATH"}) {
    identity += std::string(key) + "=" + utils::get_env(key, "") + "\n";
  }
  std::vector<std::filesystem::path> drivers;
  std::vector<std::string> directories{"/usr/lib64/dri",
                                       "/usr/lib64/dri-freeworld",
                                       "/usr/lib64/dri-nonfree",
                                       "/usr/lib/x86_64-linux-gnu/dri"};
  std::istringstream configured(utils::get_env("LIBVA_DRIVERS_PATH", ""));
  std::string directory;
  while (std::getline(configured, directory, ':')) {
    if (!directory.empty()) {
      directories.push_back(directory);
    }
  }
  for (const auto &directory : directories) {
    if (std::filesystem::is_directory(directory)) {
      for (const auto &entry : std::filesystem::directory_iterator(directory)) {
        if (entry.path().filename().string().ends_with("_drv_video.so")) {
          drivers.push_back(std::filesystem::canonical(entry.path()));
        }
      }
    }
  }
  if (drivers.empty()) {
    throw std::runtime_error("No VA driver identity found");
  }
  std::sort(drivers.begin(), drivers.end());
  drivers.erase(std::unique(drivers.begin(), drivers.end()), drivers.end());
  for (const auto &driver : drivers) {
    identity += driver.string() + file_hash(driver);
  }
  return crypto::sha256(identity);
#else
  throw std::runtime_error("SDR10 native validation is Linux-only");
#endif
}

bool valid_sdr10_receipt(const Sdr10Receipt &receipt,
                         const std::string &request_hash,
                         const std::string &runtime_hash) {
  static const std::regex caps(R"(^video/x-raw\(memory:DMABuf\),format=DMA_DRM,drm-format=P010(:0x[0-9a-fA-F]+)?$)");
  static const std::regex hash("^[0-9a-f]{64}$");
  return receipt.schema == 1 && receipt.status == "validated" && std::regex_match(request_hash, hash) &&
         std::regex_match(runtime_hash, hash) && receipt.request_sha256 == request_hash &&
         receipt.runtime_sha256 == runtime_hash && receipt.encoded_frames == SDR10_PROBE_FRAMES &&
         receipt.decoded_frames == SDR10_PROBE_FRAMES && std::regex_match(receipt.bitstream_sha256, hash) &&
         std::regex_match(receipt.producer_caps, caps);
}

std::optional<Sdr10Pipeline> load_sdr10_receipt(const std::string &path, const Sdr10Request &request) {
  try {
    if (path.empty()) {
      throw std::runtime_error("WOLF_SDR10_RECEIPT is unset; native validation must be explicitly authorized offline");
    }
    if (!std::filesystem::is_regular_file(path) || std::filesystem::file_size(path) > 16384) {
      throw std::runtime_error("Receipt must be a small regular JSON file");
    }
    auto receipt = rfl::json::load<Sdr10Receipt>(path).value();
    if (!valid_sdr10_receipt(receipt, sdr10_request_hash(request), sdr10_runtime_hash(request))) {
      throw std::runtime_error("Receipt is stale, incomplete or does not match this native pipeline/runtime/boot");
    }
    auto encoder = request.encoder_pipeline;
    const auto profile = encoder.find("profile=main,");
    if (profile == std::string::npos) {
      throw std::runtime_error("No compatible HEVC Main encoder template");
    }
    encoder.replace(profile, std::string("profile=main").size(), "profile=main-10");
    logs::log(logs::info, "[SDR10] Using explicit native encode/decode receipt {}; HDR remains OFF", path);
    return Sdr10Pipeline{receipt.producer_caps, encoder, sdr10_video_params(request.postproc)};
  } catch (const std::exception &error) {
    logs::log(logs::warning, "[SDR10] {}; keeping 8-bit capabilities (no startup probe/retry)", error.what());
    return std::nullopt;
  }
}

int sdr10_probe_worker(const std::string &request_file, const std::string &result_file, const std::string &capture) {
  auto request = rfl::json::load<Sdr10Request>(request_file).value();
  const auto runtime = sdr10_runtime_hash(request);
  auto pipeline = probe_sdr10(request.render_node,
                              request.encoder_name,
                              request.encoder_pipeline,
                              request.source,
                              request.postproc,
                              capture);
  if (!pipeline) {
    return 1;
  }
  // Written only AFTER native NULL teardown has completed. The supervising
  // validator must independently decode the capture before authorizing it.
  Sdr10Receipt result{.status = "encoded-only",
                      .request_sha256 = sdr10_request_hash(request),
                      .runtime_sha256 = runtime,
                      .producer_caps = pipeline->producer_caps,
                      .encoded_frames = SDR10_PROBE_FRAMES};
  std::ofstream output(result_file);
  output << rfl::json::write(result);
  return output ? 0 : 1;
}

} // namespace state
