#pragma once
#include <gst/gst.h>
#include <gst/allocators/gstdmabuf.h>
#include <gst/video/video.h>
#include <fcntl.h>
#include <errno.h>
#include <unistd.h>
#include <stdio.h>

static GstPadProbeReturn isolate_dma(GstPad *pad, GstPadProbeInfo *info, gpointer data) {
  GstBuffer *input = GST_PAD_PROBE_INFO_BUFFER(info);
  if (!input || !gst_buffer_n_memory(input) ||
      !gst_is_dmabuf_memory(gst_buffer_peek_memory(input, 0))) return GST_PAD_PROBE_OK;
  GstBuffer *output = gst_buffer_new();
  GstAllocator *allocator = gst_dmabuf_allocator_new();
  for (guint i = 0; i < gst_buffer_n_memory(input); i++) {
    GstMemory *m = gst_buffer_peek_memory(input, i);
    if (!gst_is_dmabuf_memory(m)) goto error;
    int fd = fcntl(gst_dmabuf_memory_get_fd(m), F_DUPFD_CLOEXEC, 0);
    if (fd < 0) goto error;
    GstMemory *copy = gst_dmabuf_allocator_alloc(allocator, fd, m->maxsize);
    if (!copy) { close(fd); goto error; }
    gst_memory_resize(copy, m->offset, m->size);
    copy->align = m->align;
    GST_MINI_OBJECT_FLAGS(copy) = GST_MINI_OBJECT_FLAGS(m);
    gst_buffer_append_memory(output, copy);
  }
  /* No pixel copy. Isolate mutable VA qdata and retain source-pool lifetime. */
  gst_buffer_copy_into(output, input,
      GST_BUFFER_COPY_FLAGS | GST_BUFFER_COPY_TIMESTAMPS, 0, -1);
  /* Generic COPY_META skips memory-tagged metadata without COPY_MEMORY.
   * Duplicated FDs preserve identical storage/layout: explicitly transform
   * every meta, and fail closed rather than silently dropping one. */
  gpointer state = NULL;
  GstMeta *meta;
  GstMetaTransformCopy region = { FALSE, 0, gst_buffer_get_size(input) };
  while ((meta = gst_buffer_iterate_meta(input, &state))) {
    if (!meta->info->transform_func || !meta->info->transform_func(output,
        meta, input, _gst_meta_transform_copy, &region)) goto error;
  }
  gst_buffer_add_parent_buffer_meta(output, input);
  GST_PAD_PROBE_INFO_DATA(info) = output;
  gst_buffer_unref(input);
  gst_object_unref(allocator);
  return GST_PAD_PROBE_OK;
error:
  fprintf(stderr, "ISOLATE_ERROR errno=%d\n", errno);
  gst_buffer_unref(output); gst_object_unref(allocator);
  GstElement *owner = gst_pad_get_parent_element(pad);
  if (owner) {
    GST_ELEMENT_ERROR(owner, RESOURCE, FAILED,
        ("Cannot isolate DMABuf memory"), ("errno=%d", errno));
    gst_object_unref(owner);
  }
  return GST_PAD_PROBE_DROP;
}
