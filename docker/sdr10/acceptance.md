# WOLF-MAIN10-DEC04: candidate, not deployment approval

## Source boundary

Integrate exactly stable `v2026.12`, commit
`1794ab4444981d4e03f71ab729f3a1d2cafcdf4b`, with the seven custom commits through
`cd3d020f570aabec8b9a8808962bc7f394ca7f27`. The live source was
`dcef39e167a866262edf35c413312e7d463abecb`. Common ancestor:
`dfbcda075e477881bf36d5cd4c55de545ddad5aa`; verified divergence **7 / 16**.
No beta-tip substitution, profile/pairing migration, production mutation, push
or publication is part of this candidate.

Retain the reviewed DMA-BUF wrapper isolation and VA-owned P010 VPP boundary,
per-consumer cadence before isolation, CSC1/CSC2 compatibility with canonical
limited BT.709/sRGB SDR output, HDR OFF and ordinary 8-bit negotiation.
Stable's per-device VA postprocessor selection now also applies to Main10.
Stable's API producer-caps, socket-wait, Intel driver and pad hotplug fixes are
retained, including the incremental image's legacy i965 package and
`GST_VA_ALL_DRIVERS=1`. Dependencies otherwise remain the frozen custom
1.28.9/compositor stack, not a claim that every dependency was rebuilt from
December upstream. The critical-artifact manifest must still verify after the
legacy driver installation.

## Why startup no longer probes

Gill reported `vcn_unified_1` timeout during `wolf_sdr10_probe_video`, followed
by context loss/SIGABRT and discovery crash-loop. The old five-second appsink
deadline bounded neither native initialization nor synchronous NULL teardown.
Disabling `WOLF_SDR_10BIT` recovered 8-bit service. This does **not** establish
the cause of the driver fault.

Startup now only loads explicit evidence. `WOLF_SDR_10BIT=TRUE` without a valid
`WOLF_SDR10_RECEIPT` leaves Main10 unadvertised and RTSP Main10 requests rejected;
there is no native startup probe, child, background probe or automatic retry.
An encoded SPS, caps, hardware model, old receipt or merely surviving startup
cannot authorize Main10. Receipt checks bind:

- exact source/encoder/postprocessor request and negotiated P010 modifier;
- Wolf executable, dependency manifest, actual critical GStreamer plugins,
  VA driver files/environment, selected physical GPU, kernel and host boot;
- 12 encoded frames, 12 independently decoded frames and a capture SHA256.

Receipts are trusted, owner-managed local evidence, **not signatures or a
security boundary against an administrator fabricating evidence**. Use an
immutable image and protect the receipt from client/app writes. Changing image,
plugins/drivers, source pipeline, GPU or boot requires native revalidation.
A reset/context loss later in the same boot must cause the owner to revoke
the receipt; this gate is not a GPU-health monitoring daemon.

## Rowan-owned native acceptance — NOT RUN by the source worker

Use the existing native harness and prior receipts described in
`/home/josh/Projects/Personal/infrastructure/wolf-runtime/docs/sdr10-deployment.md`.
No production GPU, sockets, config, app homes or services were used by CPU tests.
The source worker cannot certify that Gill's timeout has been repaired.

Before any native attempt, Rowan must approve an idle window, preserve current
8-bit recovery state, prove no occupied game/desktop lobbies, and supervise new
kernel faults. Do not retry a failing driver in a startup/restart loop.

In a disposable **exact candidate image**, with its own ports/state/runtime
directory, a read-only copy of candidate config, and only the explicitly
approved GPU devices:

```sh
# INTERNAL to the isolated candidate container, not production's supervisor.
# The container needs readable dmesg (usually CAP_SYSLOG); otherwise FAIL CLOSED.
export TMPDIR=/home/josh/.hermes/cache/scratch/wolf-december.TIWd1SWE/wolf-tmp
python3 /usr/share/wolf-build/sdr10-validate.py \
  --config /acceptance/config.toml --directory /acceptance/native \
  --encode-only --execute
```

The cached runtime deliberately does not install ffmpeg into the streaming
stack. On an acceptance host with ffmpeg/ffprobe, CPU-decode the retained files:

```sh
python3 scripts/sdr10-validate.py --directory /path/to/retained/native --decode-only
```

The first stage writes/fsyncs `attempt.lock` **before** registry/GPU work. It
never deletes that lock or retries, including after parent death, crash or a
successful attempt. It refuses to overwrite an existing receipt. Export,
native encode/teardown, and independent decoders have separate hard process
deadlines. Timeout sends SIGKILL to the process group and uses bounded reaping,
not an unbounded wait for a driver ioctl. An uninterruptible kernel task can
outlive SIGKILL; no userspace supervisor can undo a GPU-wide fault.
Externally supervise the disposable container too; killing a Docker CLI alone
is not proof that its container stopped. Never enable automatic restart for it.

The worker captures the actual compositor → interpipe → cadence → one isolator →
selected VPP → VA HEVC stream; it requires SDR Main10 SPS and sustained output
beyond the reconstruction pool. Native NULL teardown must complete before
`encoded.json` can be written. New GPU faults or inconclusive kernel log
rollover prevent `kernel-clean`. CPU validation requires every decoded frame
to be 1280×720 yuv420p10le, limited BT.709 primaries/matrix and sRGB transfer;
PQ/BT.2020, 8-bit, partial/corrupt output or a decoder error cannot pass.
Only then is `receipt.json` atomically created.

Do not invoke the internal `wolf --sdr10-probe` worker directly in service.
Never delete `attempt.lock` or use a fresh directory to dodge a failed attempt.
Rowan must first diagnose the fault, check no stuck worker/container remains,
revoke old receipts, and explicitly authorize any re-arm. Retain all failed
logs, kernel snapshots, captures, source/image IDs and the reason for re-arm.

After isolated encode/decode and clean kernel checks, Rowan may separately
authorize loading the receipt into the exact image with the same render path
and environment. The full gate still requires:

1. Repeated same-process finite native lifecycles at baseline and candidate;
   stop immediately on VA errors, zero output, context loss or VCN timeout.
2. 8-bit H.264/HEVC plus Main10 at real geometry/rates, including occupied
   120→60, 60→120, 30→120 joins/returns; preserve DMA-BUF isolation and cadence.
3. Independent decode of all captures, then real two-device Moonlight
   presentation/input/audio/gradients. A black/compositor-only probe proves
   encode format, not gameplay, precision of the original 8-bit RGBA desktop,
   unique 120 FPS frames, latency or sustained load.
4. Discovery and TLS remain available; Main10 only with matching evidence;
   active HDR OFF, CSC1/CSC2 accepted, ordinary 8-bit fallback unchanged.
5. Parsed before/after config comparison: profiles, pairings, runner/network
   settings unchanged; both deployment authorities agree; no unrelated
   containers or guest images recreated.

## Blocker and rollback

**Native Gill acceptance is unresolved; this candidate is not rollout-ready.**
Removing the hazardous startup probe prevents that startup loop; it is not a
driver-root-cause fix or a claim that native Main10 now works on Gill.

No rollout was performed, so no production rollback is needed. Retain the
current known-working 8-bit recovery (`WOLF_SDR_10BIT` disabled). If Rowan later
authorizes a rollout and finds a fault, revoke/unset `WOLF_SDR10_RECEIPT`, disable
`WOLF_SDR_10BIT`, and restore only the prior Wolf image/owned changes in BOTH
Compose authorities during an approved Wolf-only idle-window recreation.
Do not restore an old whole personal config, remove isolation, clear lobbies,
restart Docker, reset the GPU/host, or touch companion containers as a workaround.
