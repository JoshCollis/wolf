#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

using Catch::Matchers::Equals;

#include <boost/beast/_experimental/test/stream.hpp>
#include <crypto/crypto.hpp>
#include <gst/app/gstappsrc.h>
#include <moonlight/control.hpp>
#include <moonlight/protocol.hpp>
#include <rtsp/net.hpp>
#include <rtsp/parser.hpp>
#include <state/data-structures.hpp>
#include <state/sdr10.hpp>
#include <string>
using namespace std::string_literals;
using namespace state;
using namespace rtsp;
using namespace wolf::core::audio;
using namespace wolf::core;

TEST_CASE("SDR10 capability requires complete matching native encode and decode evidence", "[SDR10]") {
  const std::string request(64, 'a');
  const std::string runtime(64, 'b');
  state::Sdr10Receipt receipt{
      .schema = 1,
      .status = "validated",
      .request_sha256 = request,
      .runtime_sha256 = runtime,
      .producer_caps = "video/x-raw(memory:DMABuf),format=DMA_DRM,drm-format=P010:0x0200000020801b04",
      .encoded_frames = 12,
      .decoded_frames = 12,
      .bitstream_sha256 = std::string(64, 'c')};
  SECTION("Complete evidence passes") {
    REQUIRE(state::valid_sdr10_receipt(receipt, request, runtime));
    return;
  }
  SECTION("SPS alone is not decode evidence") {
    receipt.decoded_frames = 0;
  }
  SECTION("Partial output cannot advertise Main10") {
    receipt.encoded_frames = 4;
  }
  SECTION("An encoded-only worker result cannot advertise Main10") {
    receipt.status = "encoded-only";
  }
  SECTION("Old schema is not accepted") {
    receipt.schema = 0;
  }
  SECTION("Changed source or encoder requires revalidation") {
    receipt.request_sha256[0] = 'c';
  }
  SECTION("Changed binary driver GPU or host boot requires revalidation") {
    receipt.runtime_sha256[0] = 'c';
  }
  SECTION("Missing capture is not accepted") {
    receipt.bitstream_sha256.clear();
  }
  SECTION("Eight bit producer is not accepted") {
    receipt.producer_caps = "video/x-raw(memory:DMABuf),format=DMA_DRM,drm-format=NV12";
  }
  SECTION("Caps cannot inject another pipeline") {
    receipt.producer_caps += " ! identity";
  }
  REQUIRE_FALSE(state::valid_sdr10_receipt(receipt, request, runtime));
}

TEST_CASE("SDR10 receipt absence cannot start a native probe", "[SDR10]") {
  state::Sdr10Request request{"/no/gpu", "no-encoder", "no-encoder", "no-source", "no-postproc"};
  REQUIRE_FALSE(state::load_sdr10_receipt("", request));
  REQUIRE_FALSE(state::load_sdr10_receipt("/nonexistent/sdr10/receipt.json", request));
  // Device-specific VPP must be identical for the live consumer and probe.
  auto params = state::sdr10_video_params("varenderD129postproc");
  REQUIRE(params.find("varenderD129postproc") != std::string::npos);
  REQUIRE(params.find("vapostproc") == std::string::npos);
  REQUIRE(params.find("dmabufisolate !") == 0);
  auto consumer = state::sdr10_probe_consumer("source", "encoder", "varenderD129postproc");
  REQUIRE(consumer.find(params) != std::string::npos);
}

/**
 * In order to test rtsp::tcp_connection we create a derived class that does the opposite:
 * instead of waiting for a message; it'll first send a message and then wait for a response.
 */
class tcp_tester : public tcp_connection {

public:
  static auto create_client(asio::io_context &io_context, int port, const state::SessionsAtoms state) {
    auto tester = new tcp_tester(io_context, state);

    tcp::resolver resolver(io_context);
    asio::connect(tester->socket(), resolver.resolve("0.0.0.0", std::to_string(port)));

    return boost::shared_ptr<tcp_tester>(tester);
  }

  void run(std::string_view raw_msg, std::function<void(std::optional<RTSP_PACKET> /* response */)> on_response) {
    auto send_msg = rtsp::parse(raw_msg).value();

    send_message(send_msg, [self = shared_from_this(), on_response](auto bytes) {
      self->receive_message([self = self->shared_from_this(), on_response](auto reply_msg) {
        on_response(reply_msg);
        self->socket().close();
      });
    });

    run_context();
  }

  void run_context() {
    while (socket().is_open()) {
      ioc.run_one();
    }
  }

protected:
  explicit tcp_tester(asio::io_context &io_context, const state::SessionsAtoms state)
      : tcp_connection(io_context, state), ioc(io_context) {}

  boost::asio::io_context &ioc;
};

TEST_CASE("Custom Parser", "[RTSP]") {
  SECTION("Requests") {
    SECTION("Non valid packet") {
      auto parsed = rtsp::parse("OPTIONS rtsp://10.1.2.49:48010 RTSP/1.0"); // missing CSeq
      REQUIRE(parsed.has_value() == false);
    }

    SECTION("Basic packet") {
      auto payload = "MissingNo rtsp://1.1.1.1:1234 RTSP/1.0\r\n"
                     "CSeq: 1993\r\n\r\n"s;
      auto parsed = rtsp::parse(payload).value();

      REQUIRE(parsed.type == REQUEST);
      REQUIRE(parsed.request.type == TARGET_URI);
      REQUIRE_THAT(parsed.request.cmd, Equals("MissingNo"));
      REQUIRE_THAT(parsed.request.uri.ip, Equals("1.1.1.1"));
      REQUIRE_THAT(parsed.request.uri.protocol, Equals("rtsp"));
      REQUIRE(parsed.request.uri.port == 1234);
      REQUIRE(parsed.seq_number == 1993);

      REQUIRE(parsed.options.empty());
      REQUIRE(parsed.payloads.empty());

      // Round trip
      REQUIRE(rtsp::to_string(parsed) == rtsp::to_string(rtsp::parse(rtsp::to_string(parsed)).value()));
    }

    SECTION("Missing IP (AndroidTV)") {
      auto payload = "OPTIONS rtsp://:48010 RTSP/1.0\n"
                     "CSeq: 1\n"
                     "X-GS-ClientVersion: 14\n"
                     "Host: \n\n"s;
      auto parsed = rtsp::parse(payload).value();
      REQUIRE(parsed.type == REQUEST);
      REQUIRE(parsed.request.type == TARGET_URI);
      REQUIRE_THAT(parsed.request.cmd, Equals("OPTIONS"));
      REQUIRE_THAT(parsed.request.uri.ip, Equals(""));
      REQUIRE(parsed.request.uri.port == 48010);
      REQUIRE(parsed.seq_number == 1);

      REQUIRE(parsed.options.size() == 2);
      REQUIRE_THAT(parsed.options["X-GS-ClientVersion"], Equals("14"));
      REQUIRE_THAT(parsed.options["Host"], Equals(""));
      REQUIRE(parsed.payloads.empty());
    }

    SECTION("Stream target") {
      auto payload = "MissingNo streamid=audio/1/2/3 RTSP/1.0\r\n"
                     "CSeq: 1993\r\n\r\n"s;
      auto parsed = rtsp::parse(payload).value();

      REQUIRE(parsed.type == REQUEST);
      REQUIRE(parsed.request.type == TARGET_STREAM);
      REQUIRE_THAT(parsed.request.cmd, Equals("MissingNo"));
      REQUIRE_THAT(parsed.request.stream.type, Equals("audio"));
      REQUIRE_THAT(parsed.request.stream.params, Equals("/1/2/3"));
      REQUIRE(parsed.seq_number == 1993);

      REQUIRE(parsed.options.empty());
      REQUIRE(parsed.payloads.empty());

      // Round trip
      REQUIRE(rtsp::to_string(parsed) == rtsp::to_string(rtsp::parse(rtsp::to_string(parsed)).value()));
    }

    SECTION("Complete packet") {
      auto payload = "OPTIONS rtsp://10.1.2.49:48010 RTSP/1.0\n"
                     "CSeq: 1\n"
                     "X-GS-ClientVersion: 14\n"
                     "Host: 10.1.2.49"
                     "\r\n\r\n"
                     "v=0\n"
                     "o=android 0 14 IN IPv4 0.0.0.0\n"
                     "s=NVIDIA Streaming Client\n"
                     "a=x-nv-video[0].clientViewportWd:1920\n"
                     "a=x-nv-video[0].clientViewportHt:1080"s;
      auto parsed = rtsp::parse(payload).value();

      REQUIRE(parsed.type == REQUEST);
      REQUIRE_THAT(parsed.request.cmd, Equals("OPTIONS"));
      REQUIRE(parsed.request.type == TARGET_URI);
      REQUIRE_THAT(parsed.request.uri.ip, Equals("10.1.2.49"));
      REQUIRE_THAT(parsed.request.uri.protocol, Equals("rtsp"));
      REQUIRE(parsed.request.uri.port == 48010);
      REQUIRE(parsed.seq_number == 1);

      // Options
      REQUIRE_THAT(parsed.options["X-GS-ClientVersion"], Equals("14"));
      REQUIRE_THAT(parsed.options["Host"], Equals("10.1.2.49"));

      // Payloads
      REQUIRE_THAT(parsed.payloads[0].second, Equals("0"));
      REQUIRE_THAT(parsed.payloads[1].second, Equals("android 0 14 IN IPv4 0.0.0.0"));
      REQUIRE_THAT(parsed.payloads[2].second, Equals("NVIDIA Streaming Client"));
      REQUIRE_THAT(parsed.payloads[3].second, Equals("x-nv-video[0].clientViewportWd:1920"));
      REQUIRE_THAT(parsed.payloads[4].second, Equals("x-nv-video[0].clientViewportHt:1080"));

      // Round trip
      REQUIRE(rtsp::to_string(parsed) == rtsp::to_string(rtsp::parse(rtsp::to_string(parsed)).value()));
    }

    SECTION("Incomplete packet") {
      // We no longer try to parse an incomplete packet, we still want to be robust to those cases
      std::string payload = "ANNOUNCE streamid=control/13/0 RTSP/1.0\n"
                            "CSeq: 6\n"
                            "X-GS-ClientVersion: 14\n"
                            "Host: 192.168.1.227\n"
                            "Session:  DEADBEEFCAFE\n"
                            "Content-type: application/sdp\n"
                            "Content-length: 1347\n"
                            "\n"
                            "v=0\n"
                            "o=android 0 14 IN IPv4 192.168.1.227\n"
                            "s=NVIDIA Streaming Client\n"
                            "a=x-nv-video[0].clientViewportWd:1920 \n"
                            "a=x-nv-video[0].clientViewportHt:1080 \n"
                            "a=x-nv-video[0].maxFPS:60 \n"
                            "a=x-nv-video[0].packetSize:1392 \n"
                            "a=x-nv-video[0].rateControlMode:4 \n"
                            "a=x-nv-video[0].timeoutLengthMs:7000 \n"
                            "a=x-nv-video[0].framesWithInvalidRefThreshold:0 \n"
                            "a\n\n\n\n"
                            "💩🚽"; // We can now eat up all the extra rubbish at the end
      auto parsed = rtsp::parse(payload).value();
      REQUIRE_THAT(parsed.options["Content-length"], Equals("1347"));
      // Round trip
      REQUIRE(rtsp::to_string(parsed) == rtsp::to_string(rtsp::parse(rtsp::to_string(parsed)).value()));
    }
  }

  SECTION("Response") {
    SECTION("Non valid packet") {
      auto parsed = rtsp::parse("RTSP/1.0 200 OK"); // missing CSeq
      REQUIRE(parsed.has_value() == false);
    }

    SECTION("Basic response") {
      auto payload = "RTSP/1.0 200 OK\r\n"
                     "CSeq: 123\r\n\r\n";
      auto parsed = rtsp::parse(payload).value();

      REQUIRE(parsed.type == RESPONSE);
      REQUIRE(parsed.seq_number == 123);

      REQUIRE_THAT(parsed.response.msg, Equals("OK"));
      REQUIRE(parsed.response.status_code == 200);

      REQUIRE(parsed.payloads.empty());
      REQUIRE(parsed.options.empty());

      // Round trip
      REQUIRE(rtsp::to_string(parsed) == rtsp::to_string(rtsp::parse(rtsp::to_string(parsed)).value()));
    }

    SECTION("Complete packet") {
      auto payload = "RTSP/1.0 404 NOT OK\n"
                     "CSeq: 1\n"
                     "X-GS-ClientVersion: 14\n"
                     "Host: 10.1.2.49"
                     "\r\n\r\n"
                     "v=0\n"
                     "o=android 0 14 IN IPv4 0.0.0.0\n"
                     "s=NVIDIA Streaming Client\n"
                     "a=x-nv-video[0].clientViewportWd:1920\n"
                     "a=x-nv-video[0].clientViewportHt:1080"s;
      auto parsed = rtsp::parse(payload).value();

      REQUIRE(parsed.type == RESPONSE);
      REQUIRE_THAT(parsed.response.msg, Equals("NOT OK"));
      REQUIRE(parsed.response.status_code == 404);
      REQUIRE(parsed.seq_number == 1);

      // Options
      REQUIRE_THAT(parsed.options["X-GS-ClientVersion"], Equals("14"));
      REQUIRE_THAT(parsed.options["Host"], Equals("10.1.2.49"));

      // Payloads
      REQUIRE_THAT(parsed.payloads[0].second, Equals("0"));
      REQUIRE_THAT(parsed.payloads[1].second, Equals("android 0 14 IN IPv4 0.0.0.0"));
      REQUIRE_THAT(parsed.payloads[2].second, Equals("NVIDIA Streaming Client"));
      REQUIRE_THAT(parsed.payloads[3].second, Equals("x-nv-video[0].clientViewportWd:1920"));
      REQUIRE_THAT(parsed.payloads[4].second, Equals("x-nv-video[0].clientViewportHt:1080"));

      // Round trip
      REQUIRE(rtsp::to_string(parsed) == rtsp::to_string(rtsp::parse(rtsp::to_string(parsed)).value()));
    }
  }
}

state::SessionsAtoms test_init_state() {
  events::StreamSession session = {.display_mode = {1920, 1080, 60},
                                   .audio_channel_count = 2,
                                   .event_bus = std::make_shared<events::EventBusType>(),
                                   .app = std::make_shared<events::App>(events::App{.base = {},
                                                                                    .h264_gst_pipeline = "",
                                                                                    .hevc_gst_pipeline = "",
                                                                                    .opus_gst_pipeline = "",
                                                                                    .runner = nullptr}),
                                   .aes_key = crypto::hex_to_str("9d804e47a6aa6624b7d4b502b32cc522", true),
                                   .aes_iv = crypto::hex_to_str("01234567890", true),
                                   .rtsp_fake_ip = "00.11.22.33.44",
                                   .session_id = 1234,
                                   .ip = "127.0.0.1",
                                   .video_stream_port = 1234,
                                   .audio_stream_port = 1235,
                                   .control_stream_port = 1236};
  return std::make_shared<immer::atom<immer::vector<events::StreamSession>>>(
      immer::vector<events::StreamSession>{session});
}

TEST_CASE("SDR Main10 negotiation preserves SDR and 8-bit fallback", "[RTSP][SDR10]") {
  boost::asio::io_context ioc;
  auto sessions = test_init_state();
  auto session = sessions->load()->at(0);
  session.app->h264_gst_pipeline = "h264-8bit";
  session.app->hevc_gst_pipeline = "hevc-8bit";
  session.app->hevc_sdr10_gst_pipeline = "hevc-sdr-main10";
  auto server = tcp_server(ioc, 8080, sessions);
  std::optional<events::VideoSession> video;
  int audio_events = 0;
  auto video_handler = session.event_bus->register_handler<immer::box<events::VideoSession>>(
      [&](const immer::box<events::VideoSession> &ev) { video = *ev; });
  auto audio_handler = session.event_bus->register_handler<immer::box<events::AudioSession>>(
      [&](const immer::box<events::AudioSession> &) { ++audio_events; });

  int codec = 1;
  int depth = 1;
  int csc = 2; // BT.709, limited range
  auto expected_color_space = events::ColorSpace::BT709;
  auto expected_color_range = events::ColorRange::MPEG;
  int expected_status = 200;
  std::string expected_pipeline = "hevc-sdr-main10";
  SECTION("Main10 is a codec capability, HDR stays off") {
    auto info = moonlight::serverinfo(false, 0, 0, 0, "uuid", "Wolf", "", "", {}, 1, true, false, true);
    REQUIRE(info.get<int>("root.ServerCodecModeSupport") == (0x1 | 0x100 | 0x200));
    REQUIRE_FALSE(session.app->base.support_hdr);
    auto off = moonlight::control::hdr_mode_off_packet();
    REQUIRE(off.size() == 31);
    REQUIRE(static_cast<unsigned char>(off[0]) == 0x0e);
    REQUIRE(static_cast<unsigned char>(off[1]) == 0x01);
    REQUIRE(static_cast<unsigned char>(off[2]) == 27);
    REQUIRE(off.substr(4) == std::string(27, '\0'));
  }
  SECTION("Captured Moonlight CSC1 preference accepts canonical SDR Main10") {
    csc = 1; // Captured REC601/full preference; decoded VUI remains authoritative.
  }
  SECTION("8-bit HEVC remains 8-bit even in an opted-in app") {
    depth = 0;
    expected_pipeline = "hevc-8bit";
  }
  SECTION("8-bit HEVC keeps the requested REC601 full range") {
    depth = 0;
    csc = 1;
    expected_pipeline = "hevc-8bit";
    expected_color_space = events::ColorSpace::BT601;
    expected_color_range = events::ColorRange::JPEG;
  }
  SECTION("Probe parses the configured VA encoder ending in shorthand caps") {
    const auto pipeline = state::sdr10_probe_consumer(
        "fakesrc",
        "vah265enc aud=false b-frames=0 ref-frames=1 num-slices=1 bitrate=5000 cpb-size=167 min-qp=20 "
        "key-int-max=1024 rate-control=cbr target-usage=6 ! h265parse ! "
        "video/x-h265, profile=main-10, stream-format=byte-stream");
    REQUIRE(pipeline.starts_with(
        "fakesrc ! dmabufisolate ! capssetter caps=\"video/x-raw,colorimetry=2:3:7:1\" ! vapostproc ! "
        "video/x-raw(memory:VAMemory),format=P010_10LE,colorimetry=2:3:7:1 ! vah265enc"));
    GError *error = nullptr;
#ifdef WOLF_DMABUF_ISOLATE_PLUGIN
    auto plugin = gst_plugin_load_file(WOLF_DMABUF_ISOLATE_PLUGIN, &error);
    INFO((error ? error->message : "No DMABuf plugin load error"));
    g_clear_error(&error);
    REQUIRE(plugin);
    gst_object_unref(plugin);
#endif
    auto context = gst_parse_context_new();
    auto parsed = gst_parse_launch_full(pipeline.c_str(), context, GST_PARSE_FLAG_NONE, &error);
    REQUIRE(parsed);
    auto consumers = gst_bin_iterate_all_by_element_factory_name(GST_BIN(parsed), "dmabufisolate");
    GValue consumer = G_VALUE_INIT;
    REQUIRE(gst_iterator_next(consumers, &consumer) == GST_ITERATOR_OK);
    g_value_reset(&consumer);
    REQUIRE(gst_iterator_next(consumers, &consumer) == GST_ITERATOR_DONE);
    g_value_unset(&consumer);
    gst_iterator_free(consumers);
    // Without a GPU the VA factories may be absent. They must be the ONLY
    // missing elements, never "video" or /x-h265 URI from bad grammar.
    auto missing = gst_parse_context_get_missing_elements(context);
    if (error) {
      REQUIRE(error->code == GST_PARSE_ERROR_NO_SUCH_ELEMENT);
      REQUIRE(missing);
      REQUIRE(g_strv_length(missing) <= 2);
      for (auto element = missing; *element; ++element) {
        REQUIRE((std::string(*element) == "vah265enc" || std::string(*element) == "vapostproc"));
      }
    } else {
      REQUIRE(parsed);
    }
    if (parsed)
      gst_object_unref(parsed);
    if (error)
      g_error_free(error);
    g_strfreev(missing);
    gst_parse_context_free(context);
  }
  SECTION("No probed pipeline means no Main10") {
    session.app->hevc_sdr10_gst_pipeline.clear();
    auto info = moonlight::serverinfo(false, 0, 0, 0, "uuid", "Wolf", "", "", {}, 1, true, false);
    REQUIRE(info.get<int>("root.ServerCodecModeSupport") == (0x1 | 0x100));
    expected_status = 406;
  }
  SECTION("H264 cannot request Main10") {
    codec = 0;
    expected_status = 406;
  }
  SECTION("Other unvalidated CSC preferences remain rejected") {
    csc = 3;
    expected_status = 406;
  }
  SECTION("Undefined CSC color space is rejected") {
    csc = 6; // common-c defines color spaces 0..2, encoded in bits above range.
    expected_status = 406;
  }
  auto client = tcp_tester::create_client(ioc, 8080, sessions);
  auto request = fmt::format("ANNOUNCE rtsp://00.11.22.33.44:48010 RTSP/1.0\r\nCSeq: 6\r\n\r\n"
                             "a=x-nv-video[0].clientViewportWd:1920\n"
                             "a=x-nv-video[0].clientViewportHt:1200\n"
                             "a=x-nv-video[0].maxFPS:60\n"
                             "a=x-nv-vqos[0].bitStreamFormat:{}\n"
                             "a=x-nv-video[0].dynamicRangeMode:{}\n"
                             "a=x-nv-video[0].encoderCscMode:{}\n"
                             "a=x-ss-video[0].chromaSamplingType:0\n",
                             codec,
                             depth,
                             csc);
  client->run(request, [&](auto response) {
    REQUIRE(response);
    REQUIRE(response->response.status_code == expected_status);
    REQUIRE(response->seq_number == 6);
  });
  if (expected_status == 200) {
    REQUIRE(video);
    REQUIRE(video->gst_pipeline == expected_pipeline);
    REQUIRE(video->display_mode.width == 1920);
    REQUIRE(video->display_mode.height == 1200);
    REQUIRE(video->color_space == expected_color_space);
    REQUIRE(video->color_range == expected_color_range);
    REQUIRE(audio_events == 1);
#ifdef WOLF_HAS_CODECPARSERS
    if (depth == 1) {
      // Unchanged VPS/SPS: Main10 4:2:0, limited BT.709/sRGB (VUI 1/13/1), not PQ.
      // Validate the same truthful tags for both canonical CSC2 and captured CSC1.
      auto headers = crypto::hex_to_str(
          "0000000140010c01ffff02200000030090000003000003003fba0240"
          "0000000142010102200000030090000003000003003fa01020204d96e92930bffc00040005a808680820000003002000000303c1",
          true);
      REQUIRE(state::is_sdr10_bitstream(headers));
      REQUIRE_FALSE(state::is_sdr10_bitstream("not HEVC"));
    }
#endif
  } else {
    REQUIRE_FALSE(video);
    REQUIRE(audio_events == 0);
  }
}

#ifdef WOLF_HAS_CODECPARSERS
TEST_CASE("SDR Main10 probe requires continued output after the first SPS", "[SDR10]") {
  auto headers = crypto::hex_to_str(
      "0000000140010c01ffff02200000030090000003000003003fba0240"
      "0000000142010102200000030090000003000003003fa01020204d96e92930bffc00040005a808680820000003002000000303c1",
      true);
  unsigned buffers = state::SDR10_PROBE_FRAMES;
  bool expected = true;
  SECTION("One valid SPS then EOS is not a usable pipeline") {
    buffers = 1;
    expected = false;
  }
  SECTION("Exhausting the four-picture reconstruction pool fails the probe") {
    buffers = 4;
    expected = false;
  }
  SECTION("Continued output with valid SDR SPS passes") {}
  SECTION("Continued output without a truthful SDR SPS fails") {
    headers = "not HEVC";
    expected = false;
  }
  REQUIRE(state::SDR10_PROBE_FRAMES > 4);
  GError *error = nullptr;
  // CPU-only sample fixture, not a native VA encoder/decoded-frame acceptance test.
  gstreamer::gst_element_ptr pipeline(gst_parse_launch("appsrc name=input ! appsink name=probe sync=false", &error),
                                      [](GstElement *element) {
                                        gst_element_set_state(element, GST_STATE_NULL);
                                        gst_object_unref(element);
                                      });
  REQUIRE_FALSE(error);
  REQUIRE(pipeline);
  gstreamer::gst_element_ptr input(gst_bin_get_by_name(GST_BIN(pipeline.get()), "input"), gst_object_unref);
  gstreamer::gst_element_ptr sink(gst_bin_get_by_name(GST_BIN(pipeline.get()), "probe"), gst_object_unref);
  REQUIRE(gst_element_set_state(pipeline.get(), GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE);
  for (unsigned i = 0; i < buffers; ++i) {
    auto buffer = gst_buffer_new_allocate(nullptr, headers.size(), nullptr);
    gst_buffer_fill(buffer, 0, headers.data(), headers.size());
    REQUIRE(gst_app_src_push_buffer(GST_APP_SRC(input.get()), buffer) == GST_FLOW_OK);
  }
  REQUIRE(gst_app_src_end_of_stream(GST_APP_SRC(input.get())) == GST_FLOW_OK);
  REQUIRE(state::sdr10_probe_samples(sink.get()) == expected);
}
#endif

TEST_CASE("Commands (Payload matching)", "[RTSP]") {
  constexpr int port = 8080;
  boost::asio::io_context ioc;
  auto state = test_init_state();
  auto wolf_server = tcp_server(ioc, port, state);
  auto wolf_client = tcp_tester::create_client(ioc, port, state);

  SECTION("MissingNo") {
    wolf_client->run("MissingNo rtsp://00.11.22.33.44:48010 RTSP/1.0\r\n"
                     "CSeq: 1\r\n\r\n"sv,
                     [](std::optional<RTSP_PACKET> response) {
                       REQUIRE(response.has_value());
                       REQUIRE(response.value().response.status_code == 404);
                       REQUIRE(response.value().seq_number == 1);
                     });
  }

  SECTION("OPTION") {
    wolf_client->run("OPTIONS rtsp://00.11.22.33.44:48010 RTSP/1.0\r\n"
                     "CSeq: 1\r\n"
                     "X-GS-ClientVersion: 14\r\n"
                     "Host: 0.0.0.0"
                     "\r\n\r\n"sv,
                     [](std::optional<RTSP_PACKET> response) {
                       REQUIRE(response.has_value());
                       REQUIRE(response.value().response.status_code == 200);
                       REQUIRE(response.value().seq_number == 1);
                     });
  }

  SECTION("DESCRIBE") {
    wolf_client->run("DESCRIBE rtsp://00.11.22.33.44:48010 RTSP/1.0\n"
                     "CSeq: 2\n"
                     "X-GS-ClientVersion: 14\n"
                     "Host: 00.11.22.33.44\n"
                     "Accept: application/sdp"
                     "\r\n\r\n"sv,
                     [](std::optional<RTSP_PACKET> response) {
                       REQUIRE(response);
                       REQUIRE(response.value().response.status_code == 200);
                       REQUIRE(response.value().seq_number == 2);
                       REQUIRE(response.value().payloads.size() == 5);
                       REQUIRE_THAT(response.value().payloads[0].first, Equals("sprop-parameter-sets"));
                       REQUIRE_THAT(response.value().payloads[0].second, Equals("AAAAAU"));
                       REQUIRE_THAT(response.value().payloads[1].second, Equals("fmtp:97 surround-params=21101"));
                       REQUIRE_THAT(response.value().payloads[2].second, Equals("fmtp:97 surround-params=642014235"));
                       REQUIRE_THAT(response.value().payloads[3].second, Equals("fmtp:97 surround-params=85301467235"));
                       REQUIRE_THAT(response.value().payloads[4].second, Equals("x-ss-general.featureFlags: 3"));
                     });
  }

  SECTION("SETUP audio") {
    wolf_client->run("SETUP streamid=audio/0/0 RTSP/1.0\n"
                     "CSeq: 3\n"
                     "X-GS-ClientVersion: 14\n"
                     "Host: 00.11.22.33.44\n"
                     "Transport: unicast;X-GS-ClientPort=50000-50001\n"
                     "If-Modified-Since: Thu, 01 Jan 1970 00:00:00 GMT"
                     "\r\n\r\n"sv,
                     [](std::optional<RTSP_PACKET> response) {
                       REQUIRE(response.has_value());
                       REQUIRE(response.value().response.status_code == 200);
                       REQUIRE(response.value().seq_number == 3);

                       REQUIRE_THAT(response.value().options["Session"], Equals("DEADBEEFCAFE;timeout = 90"));
                       REQUIRE_THAT(response.value().options["Transport"], Equals(fmt::format("server_port={}", 1235)));
                     });
  }

  SECTION("SETUP video") {
    wolf_client->run("SETUP streamid=video/0/0 RTSP/1.0\n"
                     "CSeq: 4\n"
                     "X-GS-ClientVersion: 14\n"
                     "Host: 00.11.22.33.44\n"
                     "Session:  DEADBEEFCAFE\n"
                     "Transport: unicast;X-GS-ClientPort=50000-50001\n"
                     "If-Modified-Since: Thu, 01 Jan 1970 00:00:00 GMT"
                     "\r\n\r\n"sv,
                     [](std::optional<RTSP_PACKET> response) {
                       REQUIRE(response.has_value());
                       REQUIRE(response.value().response.status_code == 200);
                       REQUIRE(response.value().seq_number == 4);

                       REQUIRE_THAT(response.value().options["Session"], Equals("DEADBEEFCAFE;timeout = 90"));
                       REQUIRE_THAT(response.value().options["Transport"], Equals(fmt::format("server_port={}", 1234)));
                     });
  }

  SECTION("SETUP control") {
    wolf_client->run("SETUP streamid=control/0/0 RTSP/1.0\n"
                     "CSeq: 5\n"
                     "X-GS-ClientVersion: 14\n"
                     "Host: 00.11.22.33.44\n"
                     "Session:  DEADBEEFCAFE\n"
                     "Transport: unicast;X-GS-ClientPort=50000-50001\n"
                     "If-Modified-Since: Thu, 01 Jan 1970 00:00:00 GMT"
                     "\r\n\r\n"sv,
                     [](std::optional<RTSP_PACKET> response) {
                       REQUIRE(response.has_value());
                       REQUIRE(response.value().response.status_code == 200);
                       REQUIRE(response.value().seq_number == 5);

                       REQUIRE_THAT(response.value().options["Session"], Equals("DEADBEEFCAFE;timeout = 90"));
                       REQUIRE_THAT(response.value().options["Transport"], Equals(fmt::format("server_port={}", 1236)));
                     });
  }

  SECTION("ANNOUNCE control") {
    // This is a very long message, it'll kick the recursion in receive_message()
    wolf_client->run("ANNOUNCE streamid=control/13/0 RTSP/1.0\n"
                     "CSeq: 6\n"
                     "X-GS-ClientVersion: 14\n"
                     "Host: 00.11.22.33.44\n"
                     "Session:  DEADBEEFCAFE\n"
                     "Content-type: application/sdp\n"
                     "Content-length: 1308"
                     "\r\n\r\n" // start of payload
                     "v=0\n"
                     "o=android 0 14 IN IPv4 0.0.0.0\n"
                     "s=NVIDIA Streaming Client\n"
                     "a=x-nv-video[0].clientViewportWd:1920 \n"
                     "a=x-nv-video[0].clientViewportHt:1080 \n"
                     "a=x-nv-video[0].maxFPS:60 \n"
                     "a=x-nv-video[0].packetSize:1024 \n"
                     "a=x-nv-video[0].rateControlMode:4 \n"
                     "a=x-nv-video[0].timeoutLengthMs:7000 \n"
                     "a=x-nv-video[0].framesWithInvalidRefThreshold:0 \n"
                     "a=x-nv-video[0].initialBitrateKbps:15500 \n"
                     "a=x-nv-video[0].initialPeakBitrateKbps:15500 \n"
                     "a=x-nv-vqos[0].bw.minimumBitrateKbps:15500 \n"
                     "a=x-nv-vqos[0].bw.maximumBitrateKbps:15500 \n"
                     "a=x-nv-vqos[0].fec.enable:1 \n"
                     "a=x-nv-vqos[0].videoQualityScoreUpdateTime:5000 \n"
                     "a=x-nv-vqos[0].qosTrafficType:0 \n"
                     "a=x-nv-aqos.qosTrafficType:0 \n"
                     "a=x-nv-general.featureFlags:167 \n"
                     "a=x-nv-general.useReliableUdp:13 \n"
                     "a=x-nv-vqos[0].fec.minRequiredFecPackets:2 \n"
                     "a=x-nv-vqos[0].drc.enable:0 \n"
                     "a=x-nv-general.enableRecoveryMode:0 \n"
                     "a=x-nv-video[0].videoEncoderSlicesPerFrame:1 \n"
                     "a=x-nv-clientSupportHevc:0 \n"
                     "a=x-nv-vqos[0].bitStreamFormat:0 \n"
                     "a=x-nv-video[0].dynamicRangeMode:0 \n"
                     "a=x-nv-video[0].maxNumReferenceFrames:1 \n"
                     "a=x-nv-video[0].clientRefreshRateX100:0 \n"
                     "a=x-nv-audio.surround.numChannels:2 \n"
                     "a=x-nv-audio.surround.channelMask:3 \n"
                     "a=x-nv-audio.surround.enable:0 \n"
                     "a=x-nv-audio.surround.AudioQuality:0 \n"
                     "a=x-nv-aqos.packetDuration:5 \n"
                     "a=x-nv-video[0].encoderCscMode:0 \n"
                     "t=0 0\n"
                     "m=video 47998 \n"sv,
                     [](std::optional<RTSP_PACKET> response) {
                       REQUIRE(response.has_value());
                       REQUIRE(response.value().response.status_code == 200);
                       REQUIRE(response.value().seq_number == 6);
                     });
  }

  SECTION("Non valid payload") {
    wolf_client->run("ANNOUNCE streamid=control/13/0 RTSP/1.0\n"
                     "CSeq: 7\n"
                     "X-GS-ClientVersion: 14\n"
                     "Host: 0.0.0.0\n"
                     "Session:  DEADBEEFCAFE\n"
                     "Content-type: application/sdp\n"
                     "Content-length: 170\n"
                     "\n"
                     "v=0\n"
                     "a=x-nv-video[0].timeoutLengthM\n" // Missing :
                     "a=x-nv-vqos[0].fec.enable:YES\n"  // Non number after :
                     // The following are required fields
                     "a=x-nv-video[0].clientViewportWd:1920 \n"
                     "a=x-nv-video[0].clientViewportHt:1080 \n"
                     "a=x-nv-video[0].maxFPS:60 \n"
                     "\n\n\n\n"sv,
                     [](std::optional<RTSP_PACKET> response) {
                       REQUIRE(response.has_value());
                       REQUIRE(response.value().response.status_code == 200);
                       REQUIRE(response.value().seq_number == 7);
                     });
  }
}

TEST_CASE("Commands (IP Matching)", "[RTSP]") {
  constexpr int port = 8080;
  boost::asio::io_context ioc;
  auto state = test_init_state();
  auto wolf_server = tcp_server(ioc, port, state);
  auto wolf_client = tcp_tester::create_client(ioc, port, state);

  SECTION("MissingNo") {
    wolf_client->run("MissingNo rtsp://127.0.0.1:48010 RTSP/1.0\r\n"
                     "CSeq: 1\r\n\r\n"sv,
                     [](std::optional<RTSP_PACKET> response) {
                       REQUIRE(response.has_value());
                       REQUIRE(response.value().response.status_code == 404);
                       REQUIRE(response.value().seq_number == 1);
                     });
  }

  SECTION("OPTION") {
    wolf_client->run("OPTIONS rtsp://127.0.0.1:48010 RTSP/1.0\r\n"
                     "CSeq: 1\r\n"
                     "X-GS-ClientVersion: 14\r\n"
                     "Host: 0.0.0.0"
                     "\r\n\r\n"sv,
                     [](std::optional<RTSP_PACKET> response) {
                       REQUIRE(response.has_value());
                       REQUIRE(response.value().response.status_code == 200);
                       REQUIRE(response.value().seq_number == 1);
                     });
  }

  SECTION("DESCRIBE") {
    wolf_client->run("DESCRIBE rtsp://127.0.0.1:48010 RTSP/1.0\n"
                     "CSeq: 2\n"
                     "X-GS-ClientVersion: 14\n"
                     "Host: 0.0.0.0\n"
                     "Accept: application/sdp"
                     "\r\n\r\n"sv,
                     [](std::optional<RTSP_PACKET> response) {
                       REQUIRE(response);
                       REQUIRE(response.value().response.status_code == 200);
                       REQUIRE(response.value().seq_number == 2);
                       REQUIRE(response.value().payloads.size() == 5);
                       REQUIRE_THAT(response.value().payloads[0].first, Equals("sprop-parameter-sets"));
                       REQUIRE_THAT(response.value().payloads[0].second, Equals("AAAAAU"));
                       REQUIRE_THAT(response.value().payloads[1].second, Equals("fmtp:97 surround-params=21101"));
                       REQUIRE_THAT(response.value().payloads[2].second, Equals("fmtp:97 surround-params=642014235"));
                       REQUIRE_THAT(response.value().payloads[3].second, Equals("fmtp:97 surround-params=85301467235"));
                       REQUIRE_THAT(response.value().payloads[4].second, Equals("x-ss-general.featureFlags: 3"));
                     });
  }

  SECTION("SETUP audio") {
    wolf_client->run("SETUP streamid=audio/0/0 RTSP/1.0\n"
                     "CSeq: 3\n"
                     "X-GS-ClientVersion: 14\n"
                     "Host: 0.0.0.0\n"
                     "Transport: unicast;X-GS-ClientPort=50000-50001\n"
                     "If-Modified-Since: Thu, 01 Jan 1970 00:00:00 GMT"
                     "\r\n\r\n"sv,
                     [](std::optional<RTSP_PACKET> response) {
                       REQUIRE(response.has_value());
                       REQUIRE(response.value().response.status_code == 200);
                       REQUIRE(response.value().seq_number == 3);

                       REQUIRE_THAT(response.value().options["Session"], Equals("DEADBEEFCAFE;timeout = 90"));
                       REQUIRE_THAT(response.value().options["Transport"], Equals(fmt::format("server_port={}", 1235)));
                     });
  }

  SECTION("SETUP video") {
    wolf_client->run("SETUP streamid=video/0/0 RTSP/1.0\n"
                     "CSeq: 4\n"
                     "X-GS-ClientVersion: 14\n"
                     "Host: 0.0.0.0\n"
                     "Session:  DEADBEEFCAFE\n"
                     "Transport: unicast;X-GS-ClientPort=50000-50001\n"
                     "If-Modified-Since: Thu, 01 Jan 1970 00:00:00 GMT"
                     "\r\n\r\n"sv,
                     [](std::optional<RTSP_PACKET> response) {
                       REQUIRE(response.has_value());
                       REQUIRE(response.value().response.status_code == 200);
                       REQUIRE(response.value().seq_number == 4);

                       REQUIRE_THAT(response.value().options["Session"], Equals("DEADBEEFCAFE;timeout = 90"));
                       REQUIRE_THAT(response.value().options["Transport"], Equals(fmt::format("server_port={}", 1234)));
                     });
  }

  SECTION("SETUP control") {
    wolf_client->run("SETUP streamid=control/0/0 RTSP/1.0\n"
                     "CSeq: 5\n"
                     "X-GS-ClientVersion: 14\n"
                     "Host: 0.0.0.0\n"
                     "Session:  DEADBEEFCAFE\n"
                     "Transport: unicast;X-GS-ClientPort=50000-50001\n"
                     "If-Modified-Since: Thu, 01 Jan 1970 00:00:00 GMT"
                     "\r\n\r\n"sv,
                     [](std::optional<RTSP_PACKET> response) {
                       REQUIRE(response.has_value());
                       REQUIRE(response.value().response.status_code == 200);
                       REQUIRE(response.value().seq_number == 5);

                       REQUIRE_THAT(response.value().options["Session"], Equals("DEADBEEFCAFE;timeout = 90"));
                       REQUIRE_THAT(response.value().options["Transport"], Equals(fmt::format("server_port={}", 1236)));
                     });
  }

  SECTION("ANNOUNCE control") {
    // This is a very long message, it'll kick the recursion in receive_message()
    wolf_client->run("ANNOUNCE streamid=control/13/0 RTSP/1.0\n"
                     "CSeq: 6\n"
                     "X-GS-ClientVersion: 14\n"
                     "Host: 0.0.0.0\n"
                     "Session:  DEADBEEFCAFE\n"
                     "Content-type: application/sdp\n"
                     "Content-length: 1308"
                     "\r\n\r\n" // start of payload
                     "v=0\n"
                     "o=android 0 14 IN IPv4 0.0.0.0\n"
                     "s=NVIDIA Streaming Client\n"
                     "a=x-nv-video[0].clientViewportWd:1920 \n"
                     "a=x-nv-video[0].clientViewportHt:1080 \n"
                     "a=x-nv-video[0].maxFPS:60 \n"
                     "a=x-nv-video[0].packetSize:1024 \n"
                     "a=x-nv-video[0].rateControlMode:4 \n"
                     "a=x-nv-video[0].timeoutLengthMs:7000 \n"
                     "a=x-nv-video[0].framesWithInvalidRefThreshold:0 \n"
                     "a=x-nv-video[0].initialBitrateKbps:15500 \n"
                     "a=x-nv-video[0].initialPeakBitrateKbps:15500 \n"
                     "a=x-nv-vqos[0].bw.minimumBitrateKbps:15500 \n"
                     "a=x-nv-vqos[0].bw.maximumBitrateKbps:15500 \n"
                     "a=x-nv-vqos[0].fec.enable:1 \n"
                     "a=x-nv-vqos[0].videoQualityScoreUpdateTime:5000 \n"
                     "a=x-nv-vqos[0].qosTrafficType:0 \n"
                     "a=x-nv-aqos.qosTrafficType:0 \n"
                     "a=x-nv-general.featureFlags:167 \n"
                     "a=x-nv-general.useReliableUdp:13 \n"
                     "a=x-nv-vqos[0].fec.minRequiredFecPackets:2 \n"
                     "a=x-nv-vqos[0].drc.enable:0 \n"
                     "a=x-nv-general.enableRecoveryMode:0 \n"
                     "a=x-nv-video[0].videoEncoderSlicesPerFrame:1 \n"
                     "a=x-nv-clientSupportHevc:0 \n"
                     "a=x-nv-vqos[0].bitStreamFormat:0 \n"
                     "a=x-nv-video[0].dynamicRangeMode:0 \n"
                     "a=x-nv-video[0].maxNumReferenceFrames:1 \n"
                     "a=x-nv-video[0].clientRefreshRateX100:0 \n"
                     "a=x-nv-audio.surround.numChannels:2 \n"
                     "a=x-nv-audio.surround.channelMask:3 \n"
                     "a=x-nv-audio.surround.enable:0 \n"
                     "a=x-nv-audio.surround.AudioQuality:0 \n"
                     "a=x-nv-aqos.packetDuration:5 \n"
                     "a=x-nv-video[0].encoderCscMode:0 \n"
                     "t=0 0\n"
                     "m=video 47998 \n"sv,
                     [](std::optional<RTSP_PACKET> response) {
                       REQUIRE(response.has_value());
                       REQUIRE(response.value().response.status_code == 200);
                       REQUIRE(response.value().seq_number == 6);
                     });
  }

  SECTION("Non valid payload") {
    wolf_client->run("ANNOUNCE streamid=control/13/0 RTSP/1.0\n"
                     "CSeq: 7\n"
                     "X-GS-ClientVersion: 14\n"
                     "Host: 0.0.0.0\n"
                     "Session:  DEADBEEFCAFE\n"
                     "Content-type: application/sdp\n"
                     "Content-length: 170\n"
                     "\n"
                     "v=0\n"
                     "a=x-nv-video[0].timeoutLengthM\n" // Missing :
                     "a=x-nv-vqos[0].fec.enable:YES\n"  // Non number after :
                     // The following are required fields
                     "a=x-nv-video[0].clientViewportWd:1920 \n"
                     "a=x-nv-video[0].clientViewportHt:1080 \n"
                     "a=x-nv-video[0].maxFPS:60 \n"
                     "\n\n\n\n"sv,
                     [](std::optional<RTSP_PACKET> response) {
                       REQUIRE(response.has_value());
                       REQUIRE(response.value().response.status_code == 200);
                       REQUIRE(response.value().seq_number == 7);
                     });
  }
}
