# DMABuf metadata isolation

Imported byte-for-byte from the reviewed `infrastructure/wolf-runtime/src/`
sources (2026-11-03 incident fix). `ACCEPTED-SOURCES.sha256` preserves the two
entries from that project's accepted-source manifest; verify from this directory.
Historical comments and the plugin's **LGPL** declaration are unchanged. The
source distribution supplied no separate license file or LGPL version; this
import does not relabel it as Wolf's license.

The element duplicates DMABuf FDs into independent GstMemory wrappers without
pixel copies, transforms metadata, retains the parent buffer, and fails closed.
It isolates mutable VA qdata for each consumer, not the producer.

The historical binary SHA-256 was
`f8f3e96a8115c23972b8e58c3282403ddab8381f7823f41b80d66866964ee5fc`,
built with GCC `-shared -fPIC -O1 -Wall`, against Wolf image
`ghcr.io/games-on-whales/wolf@sha256:47ce7a0b67ee6645d2c6fefd8fdda7fee49a00e327c39597a04e84a0cd052910`
(Wolf `db709cfd3f0f49dfd7d00495940119309692b535`, GStreamer 1.26.7).
That artifact's timing-amplified dual-VA test survived 540.212 seconds with
54,974 imports and zero cross-display replacements/errors. It did not prove
sustained 60-fps playback or reproduce the uninstrumented production SIGSEGV.
A rebuild with GStreamer 1.28.9 is a **new candidate**, not that accepted binary.

Build target: `gstdmabufisolate`; install component: `dmabufisolate`.
SDR10 sessions and the startup probe share one isolator before capssetter/VA.
The existing 8-bit config's `dmabufisolate !` prefix and suffix stay unchanged:
the new SDR10 path does not reuse that video-params string or add a second prefix.

Keep the legacy exact-file external plugin bind and config for rollback until
the deployment owner verifies the baked plugin's source/hash/load and native GPU
behavior. Do not run the old private-structure trace interposer against 1.28.9.
