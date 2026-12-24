# Downstream GStreamer interpipe patch

`gst-interpipe-caps-lock.patch` applies to the upstream
`games-on-whales/gst-interpipe` commit `0c454917cb3cf4f2b2f2729f5f72a4dee072c7c9`.
The beta integration's immediate startup-abort regression reproduced a crash in
`gst_caps_intersect_full`, called by `gst_inter_pipe_sink_get_caps`: the sink
released its listener mutex before using `caps_negotiated`, while the last
listener could concurrently leave and free that caps object. Keep the caps
intersection under the existing mutex, snapshot referenced listeners for the
failure path, and observe negotiated caps/listener state under the same lock.
The failure path releases the sink mutex before calling the global leave-node
API to avoid lock-order inversion. No encoder or pipeline policy is changed.

The Linux test workflow, custom GStreamer recipe, and Wolf image all build the
same pinned source and patch. Wolf rebuilds only this plugin when starting
from the published upstream base; smoke tests verify the loaded plugin path
and the image's artifact checksum manifest includes the patched plugin.
The existing cadence tests exercise 40 immediate aborts, context loss, full
live switching and CPU DMABuf checks. Native hardware validation is separate.
