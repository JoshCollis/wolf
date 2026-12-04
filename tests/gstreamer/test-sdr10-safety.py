#!/usr/bin/env python3
"""GPU-free regressions; fake workers are deliberately not hardware acceptance."""
import importlib.util
import json
import os
from pathlib import Path
import signal
import resource
import shutil
import sys
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("validation", ROOT / "scripts/sdr10-validate.py")
validation = importlib.util.module_from_spec(SPEC)


class Safety(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
        SPEC.loader.exec_module(validation)

    def test_startup_never_encodes(self):
        source = (ROOT / "src/moonlight-server/state/configTOML.cpp").read_text()
        self.assertNotIn("sdr10 = probe_sdr10(", source)
        self.assertIn("load_sdr10_receipt(", source)

    def test_timeout_including_stuck_teardown_is_bounded_and_latched(self):
        with tempfile.TemporaryDirectory() as name:
            directory = Path(name)
            started = time.monotonic()
            with self.assertRaises((RuntimeError, TimeoutError)):
                with validation.attempt(directory):
                    validation.run_stage(
                        [sys.executable, "-c",
                         "import signal,time; signal.signal(signal.SIGTERM,signal.SIG_IGN); time.sleep(60)"],
                        directory / "worker.log", 0.15)
            self.assertLess(time.monotonic() - started, 2)
            with self.assertRaises(FileExistsError):
                with validation.attempt(directory):
                    self.fail("A failed validation must never automatically retry")
            self.assertFalse((directory / "receipt.json").exists())

    def test_crash_and_interrupted_parent_leave_latch(self):
        with tempfile.TemporaryDirectory() as name:
            directory = Path(name)
            with self.assertRaises(RuntimeError):
                with validation.attempt(directory):
                    validation.run_stage(
                        [sys.executable, "-c", "import os,signal; os.kill(os.getpid(),signal.SIGABRT)"],
                        directory / "crash.log", 2)
            self.assertTrue((directory / "attempt.lock").exists())

    def test_decoder_requires_every_frame_and_truthful_sdr(self):
        frames = [dict(pix_fmt="yuv420p10le", color_range="tv", color_space="bt709",
                       color_primaries="bt709", color_transfer="iec61966-2-1",
                       width=1280, height=720) for _ in range(12)]
        data = dict(streams=[dict(codec_name="hevc", profile="Main 10")], frames=frames)
        self.assertEqual(validation.check_decode(data), 12)
        for field, value in [("pix_fmt", "yuv420p"), ("color_transfer", "smpte2084"),
                             ("color_range", "pc"), ("color_space", "bt2020nc")]:
            altered = json.loads(json.dumps(data))
            altered["frames"][-1][field] = value
            with self.assertRaises(ValueError):
                validation.check_decode(altered)
        data["frames"].pop()
        with self.assertRaises(ValueError):
            validation.check_decode(data)

    def test_kernel_fault_or_inconclusive_log_prevents_receipt(self):
        baseline = "[1.0] boot\n"
        validation.check_kernel(baseline, baseline + "[2.0] unrelated message\n")
        for line in ["amdgpu vcn_unified_1 ring timeout", "drm GPU reset", "GPU context lost"]:
            with self.assertRaises(ValueError):
                validation.check_kernel(baseline, baseline + line)
        with self.assertRaises(ValueError):
            validation.check_kernel(baseline, "ring rolled over\n")

    @unittest.skipUnless(shutil.which("ffmpeg") and shutil.which("ffprobe"), "Optional CPU decoder tools unavailable")
    def test_real_cpu_encoded_10bit_passes_but_8bit_does_not(self):
        # Software-only samples test the independent decoder's API/format checks,
        # not VA, DMA-BUF, the native compositor or hardware acceptance.
        with tempfile.TemporaryDirectory() as name:
            directory = Path(name)
            for pix_fmt in ("yuv420p10le", "yuv420p"):
                stream = directory / f"{pix_fmt}.hevc"
                validation.run_stage(
                    ["ffmpeg", "-v", "error", "-f", "lavfi", "-i", "testsrc2=size=1280x720:rate=30",
                     "-frames:v", "12", "-pix_fmt", pix_fmt, "-c:v", "libx265", "-preset", "ultrafast",
                     "-x265-params", "pools=1:frame-threads=1:colorprim=1:transfer=13:colormatrix=1:range=limited",
                     "-color_range", "tv", "-colorspace", "bt709",
                     "-color_primaries", "bt709", "-color_trc", "iec61966-2-1", "-f", "hevc", str(stream)],
                    directory / "encode.log", 20)
                decoded = directory / "decoded.json"
                validation.run_stage(
                    ["ffprobe", "-v", "error", "-err_detect", "explode", "-select_streams", "v:0",
                     "-show_streams", "-show_frames", "-of", "json", str(stream)], decoded, 10)
                data = json.loads(decoded.read_text())
                if pix_fmt == "yuv420p10le":
                    self.assertEqual(validation.check_decode(data), 12)
                    validation.run_stage(
                        ["ffmpeg", "-v", "error", "-xerror", "-err_detect", "explode", "-hwaccel", "none",
                         "-i", str(stream), "-map", "0:v:0", "-f", "null", "-"], directory / "full.log", 10)
                else:
                    with self.assertRaises(ValueError):
                        validation.check_decode(data)


if __name__ == "__main__":
    unittest.main()
