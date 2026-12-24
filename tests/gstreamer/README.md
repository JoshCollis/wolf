# GPU-free interpipe cadence regression

```sh
cmake -S tests/gstreamer -B "$TMPDIR/wolf-cadence-build" -G Ninja
cmake --build "$TMPDIR/wolf-cadence-build"
ctest --test-dir "$TMPDIR/wolf-cadence-build" --output-on-failure -V
```

Requires Linux, GStreamer development packages, interpipe, videorate,
videotestsrc, videoconvertscale, x264, and Wolf's `dmabufisolate` plugin.
The executable accepts a config TOML path, allowing the same test binary to
exercise both the old and new `default_source` without editing the test.

Each case runs two 64×64 producers and two independent consumers, then changes
`listen-to` to join and leave a lobby with an existing consumer. It checks actual
listener routing, output counts, timestamp cadence, caps, and resident progress.
The software-encoded cases cover 120→60, 60→120, and 30→120 source switches.
Opaque P010 cases check preserved memory features, colorimetry, pixel bytes,
video metadata, parent lifetime metadata, and fresh per-output memory wrappers
after duplication/drop. Descriptors are **memfd-backed test buffers, not native
GPU DMABufs**: passing does not validate VA imports, modifiers, Main10 encoding,
color accuracy, or Moonlight playback.

A finite 12-frame probe checks EOS forwarding, including flushing any held
frame. This exact-count CPU fixture uses a live appsrc with deterministic 30 FPS
timestamps and passthrough-ts. A single duplicate first timestamp from appsink
preroll is counted separately but passed through videorate; the encoded output
must still be exactly 12. The CPU fixture declares one bounded TIME segment with
an exclusive stop of exactly 12 frames: GStreamer 1.28 can emit a final frame
again at EOS for an open segment after its early-output optimisation. The test
checks every input timestamp, frame and segment count, encoded output and EOS.
The finite queue is lossless so CPU scheduling cannot discard test frames.
Forwarded EOS remains enabled separately from other producer events. The live
switching matrix and native mode retain the real template and queue policy;
live restart-ts arrival jitter can legitimately duplicate frames during startup.

Run on the target GStreamer/interpipe versions. These are bounded correctness
tests, not performance/load tests. Native GPU acceptance is still required.

## Optional native VA mode

For a separately authorized disposable Linux container, the same executable
accepts `WOLF_CADENCE_NATIVE_CAPS`, `WOLF_CADENCE_NATIVE_PARAMS`, and
`WOLF_CADENCE_NATIVE_ENCODER` pipeline fragments, plus width/height environment
variables. Native mode requires an explicit selection (no implicit matrix):

```sh
interpipe-cadence source.toml finite 1  # 120 inputs at 30 FPS in native mode
interpipe-cadence source.toml 120:60 1 # own/request120, occupied producer60
interpipe-cadence source.toml 60:120 1
interpipe-cadence source.toml 30:120 2 # recreate the same case twice IN ONE PROCESS
```

The optional repetition count is 1..3. Native geometry defaults to 1280×720;
the supplied VPP fragment must specify matching output dimensions. The legacy
`WOLF_CADENCE_LARGE` and native `matrix` are rejected. Test baseline and candidate
using identical parameters before progressing to mixed or repeated cases.
Native mode uses real `waylanddisplaysrc` producers and encoded captures in its
working directory. The finite producer forwards EOS. Timestamp rebasing can add/drop
a few startup frames, so this native finite count allows 5%; software regression
counts stay exact. Decode captures independently; the caps alone are not proof.

Do not run against personal state/ports/homes. Stop on a GPU reset/context loss;
do not weaken memory, precision, or codec properties to obtain a passing gate.
This harness does not prove parity with Wolf's shared GstContext handling or
real client playback. Its native mode is an acceptance diagnostic, not a
production load driver or a claim that all native paths pass.

The harness latches one `FIRST_FAILURE`, checks bus errors at most every 10ms
while measuring/settling, and stops before another switch or case. Native GST
warnings containing context loss, ERROR_DEVICE_LOST or corrupt zero-length NALs
also latch failure. A 90-second active-phase watchdog and 5-second cleanup
watchdog bound process lifetime (exit124 does NOT claim successful cleanup).
The harness cannot intercept arbitrary driver stderr or monitor kernel health:
the parent must supervise those externally and stop on any new GPU fault.
NULL is synchronous by GStreamer contract; checking it is diagnostic hygiene,
not evidence of a runtime lifecycle repair.

`cadence-safety` injects CPU-only bus/zero-output/context-loss/blocked-cleanup
failures and asserts first-failure classification, no later switch/case, and
bounded exit. It also checks selectable finite same-process repetition.
Context-loss is injected after both CPU streams produce output; the bus-error
case repeats immediate startup abort 40 times, exercising the interpipe caps
lifetime fix under concurrent listener removal. Failure injections are forbidden
with native inputs. Passing these tests is not native acceptance, a HEVC fix, or
deployment readiness.
