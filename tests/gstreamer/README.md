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

A finite 12-frame probe also checks EOS forwarding, required to flush the last
frame held by videorate in the Main10 startup check.

Run on the target GStreamer/interpipe versions. These are bounded correctness
tests, not performance/load tests. Native GPU acceptance is still required.

## Optional native VA mode

For a separately authorized disposable Linux container, the same executable
accepts `WOLF_CADENCE_NATIVE_CAPS`, `WOLF_CADENCE_NATIVE_PARAMS`, and
`WOLF_CADENCE_NATIVE_ENCODER` pipeline fragments, plus width/height environment
variables. Native mode uses real `waylanddisplaysrc` producers on renderD128,
the supplied isolation/VPP/encoder path, both mixed-rate switch cases, and
encoded captures in its working directory. `WOLF_CADENCE_LARGE=1` instead runs
a finite 120-input-frame, 30-FPS producer check. Timestamp rebasing can add/drop
a few startup frames, so this native finite count allows 5%; software regression
counts stay exact. Decode captures independently; the caps alone are not proof.

Do not run against personal state/ports/homes. Stop on a GPU reset/context loss;
do not weaken memory, precision, or codec properties to obtain a passing gate.
This harness does not prove parity with Wolf's shared GstContext handling or
real client playback. Its native mode is an acceptance diagnostic, not a
production load driver or a claim that all native paths pass.
