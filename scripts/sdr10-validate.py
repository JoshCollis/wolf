#!/usr/bin/env python3
"""Explicit, single-attempt native validation. Never invoked by Wolf startup."""
import argparse
from contextlib import contextmanager
import hashlib
import json
import os
from pathlib import Path
import resource
import re
import shutil
import signal
import subprocess
import sys


@contextmanager
def attempt(directory):
    directory.mkdir(mode=0o700, parents=True, exist_ok=True)
    # Persist BEFORE launching anything, including registry/driver discovery.
    # Never clear this automatically, even on success or parent interruption.
    with (directory / "attempt.lock").open("x") as lock:
        lock.write("Native validation attempted. Review logs/kernel before any manual re-arm.\n")
        lock.flush()
        os.fsync(lock.fileno())
    fd = os.open(directory, os.O_RDONLY | os.O_DIRECTORY)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)
    if (directory / "receipt.json").exists():
        raise FileExistsError("Refusing to overwrite an existing receipt")
    yield


def run_stage(command, log, timeout):
    # File output avoids pipe backpressure/unbounded communicate buffering.
    with log.open("wb") as output:
        child = subprocess.Popen(command, stdout=output, stderr=subprocess.STDOUT, start_new_session=True)
        try:
            status = child.wait(timeout=timeout)
        except BaseException as error:
            # Do not call wait() without a deadline: an uninterruptible kernel
            # ioctl may survive SIGKILL. It cannot authorize a receipt.
            os.killpg(child.pid, signal.SIGKILL)
            try:
                child.wait(timeout=0.25)
            except subprocess.TimeoutExpired:
                pass
            if isinstance(error, subprocess.TimeoutExpired):
                raise TimeoutError(f"Deadline exceeded: {command[0]}; inspect {log}") from error
            raise
        if status:
            raise RuntimeError(f"{command[0]} failed ({status}); inspect {log}")


def check_decode(data):
    streams = data.get("streams", [])
    frames = data.get("frames", [])
    if len(streams) != 1 or streams[0].get("codec_name") != "hevc" or streams[0].get("profile") != "Main 10":
        raise ValueError("Not a decoded HEVC Main 10 stream")
    if len(frames) != 12:
        raise ValueError(f"Expected 12 decoded frames, got {len(frames)}")
    expected = dict(pix_fmt="yuv420p10le", color_range="tv", color_space="bt709",
                    color_primaries="bt709", color_transfer="iec61966-2-1", width=1280, height=720)
    if any(any(frame.get(key) != value for key, value in expected.items()) for frame in frames):
        raise ValueError("Decoded pixels/tags are not 10-bit limited BT.709/sRGB SDR")
    return len(frames)


def decode(directory):
    if not (directory / "attempt.lock").is_file() or (directory / "receipt.json").exists():
        raise ValueError("Require one completed latched native attempt, without an existing receipt")
    receipt = json.loads((directory / "encoded.json").read_text())
    if receipt.get("status") != "encoded-only" or receipt.get("encoded_frames") != 12:
        raise ValueError("No complete native worker result")
    if not (directory / "kernel-clean").is_file():
        raise ValueError("Missing kernel health check")
    stream = directory / "output.hevc"
    # Independent CPU decoder; no VA hardware decode or output reformatting.
    run_stage(["ffprobe", "-v", "error", "-err_detect", "explode", "-select_streams", "v:0",
               "-show_streams", "-show_frames", "-of", "json", str(stream)],
              directory / "decode.json", 15)
    data = json.loads((directory / "decode.json").read_text())
    decoded = check_decode(data)
    # ffprobe errors may still leave JSON. A strict ffmpeg full decode is
    # required as well; do not confuse an SPS or declared pix_fmt with pixels.
    run_stage(["ffmpeg", "-v", "error", "-xerror", "-err_detect", "explode", "-hwaccel", "none",
               "-i", str(stream), "-map", "0:v:0", "-f", "null", "-"],
              directory / "full-decode.log", 15)
    receipt.update(schema=1, status="validated", decoded_frames=decoded,
                   bitstream_sha256=hashlib.sha256(stream.read_bytes()).hexdigest())
    temporary = directory / "receipt.pending"
    with temporary.open("x") as output:
        json.dump(receipt, output, indent=2)
        output.write("\n")
        output.flush()
        os.fsync(output.fileno())
    temporary.rename(directory / "receipt.json")
    print(f"Native encode + independent CPU decode passed: {directory / 'receipt.json'}")
    print("Not deployment/multi-client acceptance. Do not retry after any kernel GPU fault.")


def check_kernel(before, after):
    # Use raw monotonic kernel timestamps. Ring-buffer rollover is inconclusive,
    # not a reason to clear the fault latch.
    if not after.startswith(before):
        raise ValueError("Kernel log rolled over/changed; owner review required")
    new = after[len(before):]
    if re.search(r"(?i)(amdgpu|drm|vcn|gpu).*(timeout|timed out|reset|fault|lost|hang|failed|error)", new):
        raise ValueError("New GPU/kernel fault; STOP, no retry or receipt")


def main():
    def interrupted(signum, _frame):
        raise RuntimeError(f"Validation interrupted by signal {signum}")

    signal.signal(signal.SIGTERM, interrupted)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--wolf", default="/wolf/wolf")
    parser.add_argument("--config", help="read-only copy of candidate config")
    parser.add_argument("--directory", type=Path, required=True, help="persistent, private acceptance directory")
    parser.add_argument("--execute", action="store_true", help="explicitly authorize ONE native GPU attempt")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--encode-only", action="store_true", help="native stage in candidate image; no capability receipt")
    mode.add_argument("--decode-only", action="store_true", help="CPU stage on a host with ffmpeg/ffprobe; no GPU access")
    args = parser.parse_args()
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    directory = args.directory.resolve()
    if args.decode_only:
        decode(directory)
        return
    if not args.execute:
        parser.error("Native GPU validation requires --execute and an owner-approved idle window")
    if not args.config:
        parser.error("--config is required for native validation")
    if not args.encode_only and not all(shutil.which(tool) for tool in ("ffmpeg", "ffprobe")):
        parser.error("CPU decoders missing: use --encode-only here then --decode-only on the acceptance host")
    with attempt(directory):
        run_stage(["dmesg", "--color=never"], directory / "kernel-before.log", 5)
        request = directory / "request.json"
        result = directory / "encoded.json"
        stream = directory / "output.hevc"
        run_stage([args.wolf, "--sdr10-export", args.config, str(request)], directory / "export.log", 15)
        # Deadline includes initialization, output, EOS, NULL teardown and exit.
        run_stage([args.wolf, "--sdr10-probe", str(request), str(result), str(stream)],
                  directory / "encode.log", 15)
        run_stage(["dmesg", "--color=never"], directory / "kernel-after.log", 5)
        check_kernel((directory / "kernel-before.log").read_text(), (directory / "kernel-after.log").read_text())
        (directory / "kernel-clean").write_text("No new GPU fault in bounded native attempt; owner must keep monitoring.\n")
        if not args.encode_only:
            decode(directory)


if __name__ == "__main__":
    try:
        main()
    except (OSError, RuntimeError, ValueError, TimeoutError) as error:
        print(f"SDR10 validation FAILED (latched, no automatic retry): {error}", file=sys.stderr)
        sys.exit(1)
