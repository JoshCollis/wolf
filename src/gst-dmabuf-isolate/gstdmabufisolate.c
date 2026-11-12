/* Isolated incident candidate. Not installed into any live container. */
#include "dmabuf-isolate.h"

typedef struct { GstBin parent; } GstDmabufIsolate;
typedef struct { GstBinClass parent; } GstDmabufIsolateClass;
G_DEFINE_TYPE(GstDmabufIsolate, gst_dmabuf_isolate, GST_TYPE_BIN)

static void gst_dmabuf_isolate_class_init(GstDmabufIsolateClass *klass) {
  GstElementClass *element = GST_ELEMENT_CLASS(klass);
  gst_element_class_set_static_metadata(element, "DMABuf metadata isolation",
      "Generic/Video", "Per-consumer DMABuf wrappers without pixel copies", "Wolf incident fixture");
  GstCaps *caps = gst_caps_new_any();
  gst_element_class_add_pad_template(element,
      gst_pad_template_new("sink", GST_PAD_SINK, GST_PAD_ALWAYS, caps));
  gst_element_class_add_pad_template(element,
      gst_pad_template_new("src", GST_PAD_SRC, GST_PAD_ALWAYS, caps));
  gst_caps_unref(caps);
}

static void gst_dmabuf_isolate_init(GstDmabufIsolate *self) {
  GstElement *identity = gst_element_factory_make("identity", NULL);
  g_assert(identity);
  gst_bin_add(GST_BIN(self), identity);
  GstPad *sink = gst_element_get_static_pad(identity, "sink");
  GstPad *src = gst_element_get_static_pad(identity, "src");
  gst_pad_add_probe(src, GST_PAD_PROBE_TYPE_BUFFER, isolate_dma, NULL, NULL);
  gst_element_add_pad(GST_ELEMENT(self), gst_ghost_pad_new("sink", sink));
  gst_element_add_pad(GST_ELEMENT(self), gst_ghost_pad_new("src", src));
  gst_object_unref(sink); gst_object_unref(src);
}

static gboolean plugin_init(GstPlugin *plugin) {
  return gst_element_register(plugin, "dmabufisolate", GST_RANK_NONE,
      gst_dmabuf_isolate_get_type());
}
#define PACKAGE "wolf-incident-dmabuf-isolation"
GST_PLUGIN_DEFINE(GST_VERSION_MAJOR, GST_VERSION_MINOR, dmabufisolate,
    "Isolated Wolf DMABuf metadata lifetime candidate", plugin_init,
    "0.1.0", "LGPL", PACKAGE, "https://github.com/games-on-whales/wolf")
