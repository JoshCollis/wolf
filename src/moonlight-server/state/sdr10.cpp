#include <state/sdr10.hpp>

#include <core/gstreamer.hpp>
#include <gst/app/gstappsink.h>
#ifdef WOLF_HAS_CODECPARSERS
#define GST_USE_UNSTABLE_API
#include <gst/codecparsers/gsth265parser.h>
#endif
#include <algorithm>
#include <helpers/utils.hpp>
#include <memory>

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

bool sdr10_probe_samples(GstElement *sink) {
  if (!sink || !GST_IS_APP_SINK(sink)) {
    return false;
  }
  const auto deadline = gst_util_get_timestamp() + 5 * GST_SECOND;
  bool valid_sps = false;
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
    const bool nonempty = map.size > 0;
    gst_buffer_unmap(buffer, &map);
    gst_sample_unref(sample);
    if (!nonempty) {
      return false;
    }
  }
  return valid_sps;
}

std::string sdr10_probe_consumer(const std::string &source, const std::string &encoder) {
  // Encoder templates can already end in shorthand caps; adjacent shorthand
  // capsfilters are not valid gst_parse_launch grammar.
  return fmt::format("{} ! {} ! {} ! capsfilter caps=\"video/x-h265,alignment=au\" ! "
                     "appsink name=sdr10_probe sync=false",
                     source,
                     SDR10_VIDEO_PARAMS,
                     encoder);
}

std::optional<Sdr10Pipeline> probe_sdr10(const std::string &render_node,
                                         const std::string &encoder_name,
                                         const std::string &encoder_pipeline,
                                         const std::string &source_template) {
  using wolf::core::gstreamer::gst_element_ptr;
  auto formats = wolf::core::gstreamer::get_dma_caps(encoder_name);
  auto converter_formats = wolf::core::gstreamer::get_dma_caps("vapostproc");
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
  auto consumer_text = sdr10_probe_consumer(probe_source, probe_encoder);
  gst_element_ptr pipeline(gst_parse_launch(consumer_text.c_str(), &error), gst_object_unref);
  if (error) {
    logs::log(logs::warning, "[SDR10] Probe could not be constructed: {}", error->message);
    g_error_free(error);
    return std::nullopt;
  }
  if (!pipeline || !producer) {
    return std::nullopt;
  }
  gst_element_ptr sink(gst_bin_get_by_name(GST_BIN(pipeline.get()), "sdr10_probe"), gst_object_unref);
  gst_element_ptr source(gst_bin_get_by_name(GST_BIN(producer.get()), "sdr10_source"), gst_object_unref);
  bool valid = false;
  if (gst_element_set_state(pipeline.get(), GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE &&
      gst_element_set_state(producer.get(), GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE) {
    valid = sdr10_probe_samples(sink.get());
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
  gst_element_set_state(pipeline.get(), GST_STATE_NULL);
  gst_element_set_state(producer.get(), GST_STATE_NULL);
  if (!valid) {
    logs::log(logs::warning, "[SDR10] Source/VA Main10/SDR VUI probe failed; keeping 8-bit capabilities");
    return std::nullopt;
  }
  logs::log(logs::info,
            "[SDR10] Verified {} encoded outputs and SDR SPS on {} ({})",
            SDR10_PROBE_FRAMES,
            render_node,
            caps);
  return Sdr10Pipeline{.producer_caps = caps, .encoder = encoder};
}

} // namespace state
