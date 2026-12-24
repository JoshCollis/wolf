#define _GNU_SOURCE
#include <gst/allocators/gstdmabuf.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

/* Real interpipe producers, a resident consumer, and a joining/leaving consumer.
 * Small images, no GPU; opaque DMABuf tests use memfd descriptors, NOT GPU imports. */
typedef struct {
  GMutex lock;
  guint count;
  GstClockTime last;
  gboolean invalid;
  gboolean dma;
  FILE *capture;
} Stats;

static GQuark owner;
static gint failed;
static const gchar *injection;
static volatile sig_atomic_t cleaning;
static const gchar *native_caps;
static const gchar *native_params;
static const gchar *native_encoder;
static guint image_width = 64, image_height = 64;
static guint probe_frames = 12;

static void fail(const gchar *kind, const gchar *format, ...) {
  if (!g_atomic_int_compare_and_exchange(&failed, FALSE, TRUE))
    return;
  va_list args;
  va_start(args, format);
  gchar *detail = g_strdup_vprintf(format, args);
  va_end(args);
  g_printerr("FIRST_FAILURE kind=%s %s\n", kind, detail);
  g_free(detail);
}

static void watchdog(int sig) {
  (void)sig;
  if (cleaning) {
    const char message[] = "WATCHDOG cleanup exceeded 5 seconds; exiting without claiming cleanup\n";
    (void)write(STDERR_FILENO, message, sizeof(message) - 1);
  } else {
    const char message[] = "WATCHDOG active phase exceeded 90 seconds\n";
    (void)write(STDERR_FILENO, message, sizeof(message) - 1);
  }
  _exit(124);
}

static void observe_diagnostic(const gchar *message) {
  if (strstr(message, "context is lost") || strstr(message, "ERROR_DEVICE_LOST") ||
      strstr(message, "contains a NAL unit of length 0"))
    fail("native-diagnostic", "%s", message);
}

static void diagnostic_log(GstDebugCategory *category,
                           GstDebugLevel level,
                           const gchar *file,
                           const gchar *function,
                           gint line,
                           GObject *object,
                           GstDebugMessage *message,
                           gpointer data) {
  (void)category;
  (void)file;
  (void)function;
  (void)line;
  (void)object;
  (void)data;
  if (level <= GST_LEVEL_WARNING)
    observe_diagnostic(gst_debug_message_get(message));
}

static void cleanup(GstElement **pipelines, guint count) {
  cleaning = TRUE;
  alarm(5);
  if (g_strcmp0(injection, "cleanup-timeout") == 0)
    for (;;)
      pause();
  for (guint i = 0; i < count; ++i) {
    GstState state = GST_STATE_VOID_PENDING;
    if (gst_element_set_state(pipelines[i], GST_STATE_NULL) == GST_STATE_CHANGE_FAILURE ||
        gst_element_get_state(pipelines[i], &state, NULL, 0) == GST_STATE_CHANGE_FAILURE || state != GST_STATE_NULL)
      fail("cleanup-state", "pipeline=%u did not reach NULL", i);
  }
  for (guint i = 0; i < count; ++i)
    gst_object_unref(pipelines[i]);
  g_print("CLEANUP complete pipelines=%u\n", count);
  cleaning = FALSE;
  alarm(90);
}

typedef struct {
  GstElement *src;
  guint fps;
  gint stop;
  GThread *thread;
} Feed;

static GstPadProbeReturn count_buffer(GstPad *pad, GstPadProbeInfo *info, gpointer data) {
  (void)pad;
  Stats *s = data;
  GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
  g_mutex_lock(&s->lock);
  if (s->capture) {
    GstMapInfo map;
    if (!gst_buffer_map(buffer, &map, GST_MAP_READ))
      s->invalid = TRUE;
    else {
      if (fwrite(map.data, 1, map.size, s->capture) != map.size)
        s->invalid = TRUE;
      gst_buffer_unmap(buffer, &map);
    }
  }
  if (s->dma) {
    GstMemory *memory = gst_buffer_peek_memory(buffer, 0);
    /* Each output must have a fresh wrapper, even duplicated frames. The
     * producer marks its own memory too, so missing/early isolation fails. */
    GstVideoMeta *meta = gst_buffer_get_video_meta(buffer);
    guint8 pixel[2] = {0};
    if (!gst_is_dmabuf_memory(memory) || gst_mini_object_get_qdata(GST_MINI_OBJECT(memory), owner) ||
        !gst_buffer_get_parent_buffer_meta(buffer) || !meta || meta->format != GST_VIDEO_FORMAT_P010_10LE ||
        pread(gst_dmabuf_memory_get_fd(memory), pixel, sizeof(pixel), 0) != sizeof(pixel) || pixel[0] != 0x40 ||
        pixel[1] != 0x55)
      s->invalid = TRUE;
    gst_mini_object_set_qdata(GST_MINI_OBJECT(memory), owner, s, NULL);
  }
  s->count++;
  s->last = GST_BUFFER_PTS(buffer);
  g_mutex_unlock(&s->lock);
  return GST_PAD_PROBE_OK;
}

static gpointer feed_dma(gpointer data) {
  Feed *feed = data;
  const gsize size = 64 * 64 * 3;
  guint8 pixels[64 * 64 * 3];
  for (gsize i = 0; i < size; i += 2) {
    pixels[i] = 0x40;
    pixels[i + 1] = 0x55;
  }
  gint64 start = g_get_monotonic_time();
  for (guint64 i = 0; !g_atomic_int_get(&feed->stop); ++i) {
    int fd = memfd_create("wolf-cadence-test", MFD_CLOEXEC);
    g_assert(fd >= 0);
    g_assert(ftruncate(fd, size) == 0);
    g_assert(pwrite(fd, pixels, size, 0) == (ssize_t)size);
    GstAllocator *allocator = gst_dmabuf_allocator_new();
    GstMemory *memory = gst_dmabuf_allocator_alloc(allocator, fd, size);
    gst_mini_object_set_qdata(GST_MINI_OBJECT(memory), owner, GINT_TO_POINTER(1), NULL);
    GstBuffer *buffer = gst_buffer_new();
    gst_buffer_append_memory(buffer, memory);
    gst_buffer_add_video_meta(buffer, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_P010_10LE, 64, 64);
    GST_BUFFER_PTS(buffer) = gst_util_uint64_scale(i, GST_SECOND, feed->fps);
    GST_BUFFER_DURATION(buffer) = GST_SECOND / feed->fps;
    gst_object_unref(allocator);
    if (gst_app_src_push_buffer(GST_APP_SRC(feed->src), buffer) != GST_FLOW_OK)
      break;
    gint64 delay = start + (i + 1) * G_USEC_PER_SEC / feed->fps - g_get_monotonic_time();
    if (delay > 0)
      g_usleep(delay);
  }
  return NULL;
}

static GstElement *parse(const gchar *text) {
  GError *error = NULL;
  GstElement *pipeline = gst_parse_launch(text, &error);
  if (error)
    g_error("Pipeline: %s\n%s", error->message, text);
  g_assert(pipeline);
  return pipeline;
}

static gchar *replace(const gchar *text, const gchar *from, const gchar *to) {
  gchar **parts = g_strsplit(text, from, -1);
  gchar *result = g_strjoinv(to, parts);
  g_strfreev(parts);
  return result;
}

static gchar *source(const gchar *template, const gchar *id, guint fps) {
  gchar *a = replace(template, "{}", id);
  gchar *b = replace(a, "{session_id}", id);
  gchar *rate = g_strdup_printf("%u", fps);
  gchar *c = replace(b, "{fps}", rate);
  gchar *vbv = g_strdup_printf("%u", 5000 / fps);
  gchar *result = replace(c, "{vbv_buffer_size}", vbv);
  g_free(a);
  g_free(b);
  g_free(rate);
  g_free(c);
  g_free(vbv);
  return result;
}

static GstElement *producer(const gchar *id, guint fps, gboolean dma, Feed *feed) {
  if (native_caps) {
    gchar *text = g_strdup_printf(
        "waylanddisplaysrc name=generator render-node=/dev/dri/renderD128 hdr=false dynamic-hdr=false ! "
        "%s,width=%u,height=%u,framerate=%u/1 ! interpipesink name=%s_video sync=true async=false max-buffers=1",
        native_caps,
        image_width,
        image_height,
        fps,
        id);
    GstElement *p = parse(text);
    g_free(text);
    return p;
  }
  gchar *text = dma ? g_strdup_printf(
                          "appsrc name=generator is-live=true format=time "
                          "caps=\"video/"
                          "x-raw(memory:DMABuf),format=DMA_DRM,drm-format=P010,colorimetry=2:3:7:1,width=64,height="
                          "64,framerate=%u/1\" ! "
                          "interpipesink name=%s_video sync=true async=false max-buffers=1",
                          fps,
                          id)
                    : g_strdup_printf("videotestsrc name=generator is-live=true pattern=black ! "
                                      "video/x-raw,format=NV12,width=64,height=64,framerate=%u/1 ! "
                                      "interpipesink name=%s_video sync=true async=false max-buffers=1",
                                      fps,
                                      id);
  GstElement *p = parse(text);
  g_free(text);
  if (dma) {
    feed->src = gst_bin_get_by_name(GST_BIN(p), "generator");
    feed->fps = fps;
  }
  return p;
}

static GstElement *consumer(const gchar *template, const gchar *id, guint fps, gboolean dma, Stats *stats) {
  gchar *src = source(template, id, fps);
  if (native_caps) {
    gchar *params = source(native_params, id, fps);
    gchar *encoder = source(native_encoder, id, fps);
    gchar *text = g_strdup_printf("%s ! %s ! %s ! fakesink name=sink sync=false async=false", src, params, encoder);
    GstElement *p = parse(text);
    g_free(src);
    g_free(params);
    g_free(encoder);
    g_free(text);
    GstElement *sink = gst_bin_get_by_name(GST_BIN(p), "sink");
    GstPad *pad = gst_element_get_static_pad(sink, "sink");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, count_buffer, stats, NULL);
    gst_object_unref(pad);
    gst_object_unref(sink);
    return p;
  }
  gchar *text = g_strdup_printf("%s ! %s %s fakesink name=sink sync=false async=false",
                                src,
                                g_strcmp0(injection, "zero") == 0 && g_str_equal(id, "own") ? "valve drop=true !" : "",
                                dma ? "dmabufisolate !"
                                    : "videoconvertscale ! video/x-raw,format=NV12,width=64,height=64 ! "
                                      "x264enc tune=zerolatency speed-preset=ultrafast threads=1 !");
  GstElement *p = parse(text);
  g_free(text);
  g_free(src);
  GstElement *sink = gst_bin_get_by_name(GST_BIN(p), "sink");
  GstPad *pad = gst_element_get_static_pad(sink, "sink");
  stats->dma = dma;
  gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, count_buffer, stats, NULL);
  gst_object_unref(pad);
  gst_object_unref(sink);
  return p;
}

static void check_bus(GstElement *p) {
  GstBus *bus = gst_element_get_bus(p);
  GstMessage *message;
  while ((message = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR))) {
    GError *error = NULL;
    gchar *debug = NULL;
    gst_message_parse_error(message, &error, &debug);
    g_printerr("ERROR %s: %s (%s)\n", GST_OBJECT_NAME(message->src), error->message, debug ? debug : "");
    fail("bus-error", "%s: %s (%s)", GST_OBJECT_NAME(message->src), error->message, debug ? debug : "");
    g_error_free(error);
    g_free(debug);
    gst_message_unref(message);
  }
  gst_object_unref(bus);
}

static gboolean wait_checked(GstElement **pipelines, guint count, gint64 duration) {
  gint64 until = g_get_monotonic_time() + duration;
  do {
    for (guint i = 0; i < count; ++i)
      check_bus(pipelines[i]);
    if (g_atomic_int_get(&failed))
      return FALSE;
    gint64 left = until - g_get_monotonic_time();
    if (left <= 0)
      return TRUE;
    g_usleep(MIN(left, 10000));
  } while (TRUE);
}

static void
measure(GstElement *p, Stats *s, guint expected, const gchar *label, GstElement **pipelines, guint pipeline_count) {
  g_mutex_lock(&s->lock);
  guint before = s->count;
  GstClockTime first = s->last;
  g_mutex_unlock(&s->lock);
  if (!wait_checked(pipelines, pipeline_count, G_USEC_PER_SEC))
    return;
  g_mutex_lock(&s->lock);
  guint count = s->count - before;
  double fps = s->last > first ? count * 1e9 / (s->last - first) : 0;
  gboolean invalid = s->invalid;
  g_mutex_unlock(&s->lock);
  GstElement *sink = gst_bin_get_by_name(GST_BIN(p), "sink");
  GstPad *pad = gst_element_get_static_pad(sink, "sink");
  GstCaps *caps = gst_pad_get_current_caps(pad);
  gint n = 0, d = 0;
  const GstStructure *structure = caps ? gst_caps_get_structure(caps, 0) : NULL;
  gboolean valid = structure && gst_structure_get_fraction(structure, "framerate", &n, &d) && n == (gint)expected &&
                   d == 1 && count >= expected * .8 && count <= expected * 1.2 && fps >= expected * .95 &&
                   fps <= expected * 1.05 && !invalid;
  if (s->dma) {
    valid &= structure && gst_caps_features_contains(gst_caps_get_features(caps, 0), "memory:DMABuf") &&
             g_strcmp0(gst_structure_get_string(structure, "format"), "DMA_DRM") == 0 &&
             g_strcmp0(gst_structure_get_string(structure, "drm-format"), "P010") == 0 &&
             g_strcmp0(gst_structure_get_string(structure, "colorimetry"), "2:3:7:1") == 0;
  }
  gchar *cs = caps ? gst_caps_to_string(caps) : g_strdup("NULL");
  g_print("%s %s frames=%u pts_fps=%.2f caps=%s\n", valid ? "PASS" : "FAIL", label, count, fps, cs);
  if (!valid)
    fail(count == 0 ? "zero-output" : "cadence", "%s frames=%u pts_fps=%.2f caps=%s", label, count, fps, cs);
  if (native_caps && valid) {
    GstElement *encoder = gst_bin_get_by_name(GST_BIN(p), "cadence_encoder");
    if (encoder) {
      guint bitrate = 0, cpb = 0;
      g_object_get(encoder, "bitrate", &bitrate, "cpb-size", &cpb, NULL);
      g_print("EFFECTIVE bitrate=%u cpb-size=%u\n", bitrate, cpb);
      gst_object_unref(encoder);
    }
  }
  g_free(cs);
  if (caps)
    gst_caps_unref(caps);
  gst_object_unref(pad);
  gst_object_unref(sink);
}

static void run_case(const gchar *template, guint own_fps, guint lobby_fps, gboolean dma) {
  g_print("CASE own=%u lobby=%u dma=%d native=%d\n", own_fps, lobby_fps, dma, native_caps != NULL);
  Stats joining = {0}, resident = {0};
  Feed feeds[2] = {{0}, {0}};
  g_mutex_init(&joining.lock);
  g_mutex_init(&resident.lock);
  if (native_caps) {
    gchar *name = g_strdup_printf("own%u-lobby%u-joining.encoded", own_fps, lobby_fps);
    joining.capture = fopen(name, "wb");
    g_assert(joining.capture);
    g_free(name);
    name = g_strdup_printf("own%u-lobby%u-resident.encoded", own_fps, lobby_fps);
    resident.capture = fopen(name, "wb");
    g_assert(resident.capture);
    g_free(name);
  }
  GstElement *a = producer("own", own_fps, dma, &feeds[0]), *b = producer("lobby", lobby_fps, dma, &feeds[1]);
  GstElement *c = consumer(template, "own", own_fps, dma, &joining);
  GstElement *r = consumer(template, "lobby", lobby_fps, dma, &resident);
  GstElement *pipelines[] = {c, r, a, b};
  for (guint i = 0; i < G_N_ELEMENTS(pipelines); ++i)
    if (gst_element_set_state(pipelines[i], GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
      fail("start-state", "pipeline=%u failed PLAYING", i);
      break;
    }
  if (g_strcmp0(injection, "error") == 0) {
    GError *error = g_error_new_literal(GST_CORE_ERROR, GST_CORE_ERROR_FAILED, "injected bus error");
    gst_element_post_message(c, gst_message_new_error(GST_OBJECT(c), error, "CPU-only injection"));
    g_error_free(error);
  }
  if (g_strcmp0(injection, "context-loss") == 0) {
    /* A device-loss diagnostic describes a running encoder, not concurrent
     * initial caps negotiation. Wait for both synthetic streams to produce
     * output, then inject before any measurement, routing change or next case.
     * The separate injected bus-error case still covers immediate startup abort. */
    const gint64 deadline = g_get_monotonic_time() + G_USEC_PER_SEC;
    gboolean ready = FALSE;
    while (wait_checked(pipelines, G_N_ELEMENTS(pipelines), 10000)) {
      g_mutex_lock(&joining.lock);
      guint joining_count = joining.count;
      g_mutex_unlock(&joining.lock);
      g_mutex_lock(&resident.lock);
      guint resident_count = resident.count;
      g_mutex_unlock(&resident.lock);
      if (joining_count && resident_count) {
        ready = TRUE;
        break;
      }
      if (g_get_monotonic_time() >= deadline)
        break;
    }
    if (ready)
      observe_diagnostic("injected ERROR_DEVICE_LOST");
    else
      fail("zero-output", "context-loss fixture did not establish both streams");
  }
  if (g_strcmp0(injection, "cleanup-timeout") == 0)
    fail("injected-cleanup", "CPU-only cleanup watchdog test");
  if (dma)
    for (guint i = 0; i < 2; ++i)
      feeds[i].thread = g_thread_new("P010-feed", feed_dma, &feeds[i]);
  gchar *name = g_strdup("interpipesrc_own_video");
  GstElement *src = gst_bin_get_by_name(GST_BIN(c), name);
  g_free(name);
  g_assert(src);
  for (guint stage = 0; stage < 3; ++stage) {
    if (!wait_checked(pipelines, G_N_ELEMENTS(pipelines), 0))
      break;
    if (stage) {
      g_print("SWITCH stage=%u\n", stage);
      g_object_set(src, "listen-to", stage == 1 ? "lobby_video" : "own_video", NULL);
    }
    if (!wait_checked(pipelines, G_N_ELEMENTS(pipelines), 300000))
      break;
    gchar *listening = NULL;
    g_object_get(src, "listen-to", &listening, NULL);
    GstElement *own_sink = gst_bin_get_by_name(GST_BIN(a), "own_video");
    GstElement *lobby_sink = gst_bin_get_by_name(GST_BIN(b), "lobby_video");
    guint own_listeners = 0, lobby_listeners = 0;
    g_object_get(own_sink, "num-listeners", &own_listeners, NULL);
    g_object_get(lobby_sink, "num-listeners", &lobby_listeners, NULL);
    if (g_strcmp0(listening, stage == 1 ? "lobby_video" : "own_video") || own_listeners != (stage == 1 ? 0u : 1u) ||
        lobby_listeners != (stage == 1 ? 2u : 1u)) {
      g_printerr("FAIL switch stage=%u listen-to=%s listeners=%u/%u\n",
                 stage,
                 listening,
                 own_listeners,
                 lobby_listeners);
      fail("routing", "stage=%u listen-to=%s listeners=%u/%u", stage, listening, own_listeners, lobby_listeners);
    }
    g_free(listening);
    gst_object_unref(own_sink);
    gst_object_unref(lobby_sink);
    if (g_atomic_int_get(&failed))
      break;
    gchar *label = g_strdup_printf("%s own=%u lobby=%u stage=%u",
                                   native_caps ? "native-VA" : (dma ? "opaque-P010-DMABuf" : "x264"),
                                   own_fps,
                                   lobby_fps,
                                   stage);
    measure(c, &joining, own_fps, label, pipelines, G_N_ELEMENTS(pipelines));
    g_free(label);
    if (g_atomic_int_get(&failed))
      break;
    if (stage == 1)
      measure(r, &resident, lobby_fps, "resident still flowing", pipelines, G_N_ELEMENTS(pipelines));
  }
  gst_object_unref(src);
  if (dma)
    for (guint i = 0; i < 2; ++i) {
      g_atomic_int_set(&feeds[i].stop, TRUE);
      g_thread_join(feeds[i].thread);
      gst_object_unref(feeds[i].src);
    }
  cleanup(pipelines, G_N_ELEMENTS(pipelines));
  g_mutex_clear(&joining.lock);
  g_mutex_clear(&resident.lock);
  if (joining.capture)
    fclose(joining.capture);
  if (resident.capture)
    fclose(resident.capture);
}

typedef struct {
  guint count;
  guint segments;
  guint preroll;
  gboolean invalid;
} FiniteInput;

static GstPadProbeReturn finite_input(GstPad *pad, GstPadProbeInfo *info, gpointer data) {
  (void)pad;
  FiniteInput *input = data;
  if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM) {
    GstEvent *event = GST_PAD_PROBE_INFO_EVENT(info);
    if (GST_EVENT_TYPE(event) == GST_EVENT_SEGMENT) {
      input->segments++;
      /* The synthetic clip has a known, exclusive end time. With an open
       * segment, GStreamer 1.28 may push the final frame immediately and
       * then duplicate it at EOS. Declare the real end of this finite clip. */
      GstSegment segment;
      gst_event_copy_segment(event, &segment);
      if (segment.format != GST_FORMAT_TIME || segment.start != 0)
        input->invalid = TRUE;
      else {
        segment.stop = gst_util_uint64_scale(probe_frames, GST_SECOND, 30);
        segment.duration = segment.stop;
        GstEvent *bounded = gst_event_new_segment(&segment);
        gst_event_set_seqnum(bounded, gst_event_get_seqnum(event));
        GST_PAD_PROBE_INFO_DATA(info) = bounded;
        gst_event_unref(event);
      }
    }
    return GST_PAD_PROBE_OK;
  }
  GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
  /* Appsink may forward the first sample both as preroll and as its first
   * regular sample. Count that one identical timestamp separately, but pass
   * it through: videorate must still produce exactly the finite clip. */
  if (input->count == 1 && !input->preroll && GST_BUFFER_PTS(buffer) == 0 &&
      GST_BUFFER_DURATION(buffer) == GST_SECOND / 30) {
    input->preroll++;
    return GST_PAD_PROBE_OK;
  }
  GstClockTime pts = gst_util_uint64_scale(input->count, GST_SECOND, 30);
  GstClockTime duration = gst_util_uint64_scale(input->count + 1, GST_SECOND, 30) - pts;
  if (GST_BUFFER_PTS(buffer) != pts || GST_BUFFER_DURATION(buffer) != duration)
    input->invalid = TRUE;
  input->count++;
  return GST_PAD_PROBE_OK;
}

static void finite_probe(const gchar *template) {
  g_print("CASE finite frames=%u native=%d\n", probe_frames, native_caps != NULL);
  Stats stats = {0};
  if (native_caps) {
    stats.capture = fopen("finite.encoded", "wb");
    g_assert(stats.capture);
  }
  Feed unused = {0};
  g_mutex_init(&stats.lock);
  /* Drive a live appsrc with precisely timestamped synthetic frames, rather
   * than relying on videotestsrc clock timing. Keep the native diagnostic's
   * real producer and timestamps unchanged. */
  GstElement *p = native_caps ? producer("own", 30, FALSE, &unused)
                              : parse("appsrc name=generator is-live=true format=time block=true "
                                      "caps=video/x-raw,format=NV12,width=64,height=64,framerate=30/1 ! "
                                      "interpipesink name=own_video sync=true async=false max-buffers=1");
  GstElement *generator = gst_bin_get_by_name(GST_BIN(p), "generator");
  GstElement *inter = gst_bin_get_by_name(GST_BIN(p), "own_video");
  if (native_caps)
    g_object_set(generator, "num-buffers", probe_frames, NULL);
  /* Like the SDR10 startup probe, a finite interpipe producer must forward EOS
   * so videorate can flush any held frame and downstream encoders can drain. */
  g_object_set(inter, "forward-eos", TRUE, NULL);
  GstElement *c = consumer(template, "own", 30, FALSE, &stats);
  FiniteInput input = {0};
  if (!native_caps) {
    /* Preserve exact 0-based timestamps in the finite CPU fixture. The
     * live switching matrix still exercises the unmodified template. */
    GstElement *src = gst_bin_get_by_name(GST_BIN(c), "interpipesrc_own_video");
    g_assert(src);
    gst_util_set_object_arg(G_OBJECT(src), "stream-sync", "passthrough-ts");
    /* Appsrc already emits its own TIME segment; forwarding a second initial
     * segment after the first frame would close the bounded clip early.
     * EOS is forwarded separately (accept-eos-event stays enabled). */
    g_object_set(src,
                 "format",
                 GST_FORMAT_TIME,
                 "accept-events",
                 FALSE,
                 "max-buffers",
                 (guint64)probe_frames + 1,
                 NULL);
    /* A finite lossless fixture must not discard a sample if CPU scheduling
     * stalls the test encoder briefly. The real live queue stays in the matrix. */
    gst_util_set_object_arg(G_OBJECT(src), "leaky-type", "none");
    GstPad *pad = gst_element_get_static_pad(src, "src");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, finite_input, &input, NULL);
    gst_object_unref(pad);
    gst_object_unref(src);
  }
  if (gst_element_set_state(c, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
    fail("start-state", "finite consumer PLAYING failed");
  if (!native_caps && !g_atomic_int_get(&failed)) {
    GstState state = GST_STATE_VOID_PENDING;
    if (gst_element_get_state(c, &state, NULL, GST_SECOND) == GST_STATE_CHANGE_FAILURE || state != GST_STATE_PLAYING)
      fail("start-state", "finite CPU consumer did not reach PLAYING");
  }
  if (!g_atomic_int_get(&failed) && gst_element_set_state(p, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
    fail("start-state", "finite producer PLAYING failed");
  if (!native_caps && !g_atomic_int_get(&failed)) {
    for (guint i = 0; i < probe_frames; ++i) {
      GstBuffer *buffer = gst_buffer_new_allocate(NULL, 64 * 64 * 3 / 2, NULL);
      gst_buffer_memset(buffer, 0, 16, 64 * 64);
      gst_buffer_memset(buffer, 64 * 64, 128, 64 * 64 / 2);
      GST_BUFFER_PTS(buffer) = gst_util_uint64_scale(i, GST_SECOND, 30);
      GST_BUFFER_DURATION(buffer) = gst_util_uint64_scale(i + 1, GST_SECOND, 30) - GST_BUFFER_PTS(buffer);
      if (gst_app_src_push_buffer(GST_APP_SRC(generator), buffer) != GST_FLOW_OK) {
        fail("finite-input", "appsrc rejected buffer %u", i);
        break;
      }
    }
    if (!g_atomic_int_get(&failed) && gst_app_src_end_of_stream(GST_APP_SRC(generator)) != GST_FLOW_OK)
      fail("finite-input", "appsrc rejected EOS");
  }
  GstBus *bus = gst_element_get_bus(c);
  GstMessage *eos = NULL;
  gint64 start = g_get_monotonic_time();
  while (!eos && !g_atomic_int_get(&failed) && g_get_monotonic_time() - start < 7 * G_USEC_PER_SEC) {
    check_bus(p);
    eos = gst_bus_timed_pop_filtered(bus, 10 * GST_MSECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    g_mutex_lock(&stats.lock);
    guint count = stats.count;
    g_mutex_unlock(&stats.lock);
    if (!count && g_get_monotonic_time() - start > G_USEC_PER_SEC)
      fail("zero-output", "finite producer has no encoded output");
  }
  if (eos && GST_MESSAGE_TYPE(eos) == GST_MESSAGE_ERROR) {
    GError *error = NULL;
    gst_message_parse_error(eos, &error, NULL);
    fail("bus-error", "finite: %s", error->message);
    g_error_free(error);
  }
  gst_object_unref(generator);
  gst_object_unref(inter);
  GstElement *pipelines[] = {c, p};
  cleanup(pipelines, G_N_ELEMENTS(pipelines));
  /* restart-ts timestamps live arrival, so native startup can legitimately
   * duplicate/drop a few frames. Still require sustained output beyond the pool. */
  gboolean count_valid = native_caps ? stats.count >= probe_frames * .95 && stats.count <= probe_frames * 1.05
                                     : stats.count == probe_frames;
  if (!native_caps) {
    gboolean input_valid = input.count == probe_frames && input.segments == 1 && !input.invalid;
    g_print("%s finite input frames=%u expected=%u preroll=%u segments=%u valid-timestamps=%d\n",
            input_valid ? "PASS" : "FAIL",
            input.count,
            probe_frames,
            input.preroll,
            input.segments,
            !input.invalid);
    if (!input_valid)
      fail("finite-input", "incorrect frame count, timestamp sequence or segment count");
  }
  gboolean valid = !g_atomic_int_get(&failed) && eos && GST_MESSAGE_TYPE(eos) == GST_MESSAGE_EOS && count_valid;
  g_print("%s finite probe frames=%u expected=%u\n", valid ? "PASS" : "FAIL", stats.count, probe_frames);
  if (!valid)
    fail("finite-output", "frames=%u expected=%u", stats.count, probe_frames);
  if (eos)
    gst_message_unref(eos);
  gst_object_unref(bus);
  g_mutex_clear(&stats.lock);
  if (stats.capture)
    fclose(stats.capture);
}

int main(int argc, char **argv) {
  gst_init(&argc, &argv);
  signal(SIGALRM, watchdog);
  alarm(90);
  const gchar *mode = argc >= 3 ? argv[2] : "matrix";
  guint repeat = argc == 4 ? (guint)g_ascii_strtoull(argv[3], NULL, 10) : 1;
  if (argc < 2 || argc > 4 || repeat < 1 || repeat > 3 ||
      (!g_str_equal(mode, "matrix") && !g_str_equal(mode, "finite") && !g_str_equal(mode, "120:60") &&
       !g_str_equal(mode, "60:120") && !g_str_equal(mode, "30:120"))) {
    g_printerr("usage: %s config.v8.toml [matrix|finite|120:60|60:120|30:120] [repeat:1..3]\n", argv[0]);
    return 2;
  }
  gchar *config = NULL;
  g_assert(g_file_get_contents(argv[1], &config, NULL, NULL));
  const gchar *start = strstr(config, "default_source = '");
  g_assert(start);
  start += strlen("default_source = '");
  const gchar *end = strchr(start, '\'');
  g_assert(end);
  gchar *template = g_strndup(start, end - start);
  owner = g_quark_from_static_string("wolf-cadence-test-owner");
  native_caps = g_getenv("WOLF_CADENCE_NATIVE_CAPS");
  native_params = g_getenv("WOLF_CADENCE_NATIVE_PARAMS");
  native_encoder = g_getenv("WOLF_CADENCE_NATIVE_ENCODER");
  injection = g_getenv("WOLF_CADENCE_INJECT");
  if (native_caps) {
    if (!native_params || !native_encoder || g_str_equal(mode, "matrix") || injection ||
        g_getenv("WOLF_CADENCE_LARGE")) {
      g_printerr("Native mode requires one explicit case/finite; matrix, legacy LARGE and injection are forbidden\n");
      return 2;
    }
    const gchar *width = g_getenv("WOLF_CADENCE_WIDTH"), *height = g_getenv("WOLF_CADENCE_HEIGHT");
    image_width = width ? atoi(width) : 1280;
    image_height = height ? atoi(height) : 720;
    probe_frames = 120;
    gst_debug_set_default_threshold(GST_LEVEL_WARNING);
    gst_debug_add_log_function(diagnostic_log, NULL, NULL);
  }
  g_print("%s\n", gst_version_string());
  for (guint i = 0; i < repeat && !g_atomic_int_get(&failed); ++i) {
    if (g_str_equal(mode, "finite"))
      finite_probe(template);
    else if (!g_str_equal(mode, "matrix")) {
      guint own = 0, lobby = 0;
      (void)sscanf(mode, "%u:%u", &own, &lobby);
      run_case(template, own, lobby, FALSE);
    } else {
      const guint rates[][3] = {{120, 60, FALSE}, {60, 120, FALSE}, {30, 120, FALSE}, {120, 60, TRUE}, {30, 120, TRUE}};
      for (guint j = 0; j < G_N_ELEMENTS(rates) && !g_atomic_int_get(&failed); ++j)
        run_case(template, rates[j][0], rates[j][1], rates[j][2]);
      if (!g_atomic_int_get(&failed))
        finite_probe(template);
    }
  }
  if (native_caps)
    gst_debug_remove_log_function(diagnostic_log);
  g_free(template);
  g_free(config);
  return failed ? 1 : 0;
}
