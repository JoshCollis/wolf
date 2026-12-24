"""CPU-only failure injection. No native environment or devices are used."""
import os
import subprocess
import sys
import time
import unittest

BINARY, CONFIG = sys.argv[1:3]
sys.argv = sys.argv[:1]


class SafetyTests(unittest.TestCase):
    def run_probe(self, mode="120:60", injection=None, repeat="2"):
        env = {k: v for k, v in os.environ.items() if not k.startswith("WOLF_CADENCE_")}
        if injection:
            env["WOLF_CADENCE_INJECT"] = injection
        start = time.monotonic()
        result = subprocess.run([BINARY, CONFIG, mode, repeat], env=env,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                text=True, timeout=12)
        return result, time.monotonic() - start

    def assert_stopped(self, injection, kind):
        result, elapsed = self.run_probe(injection=injection)
        self.assertEqual(result.returncode, 1, result.stdout)
        self.assertEqual(result.stdout.count("FIRST_FAILURE"), 1, result.stdout)
        self.assertIn("kind=" + kind, result.stdout)
        self.assertIn("CLEANUP complete", result.stdout)
        self.assertNotIn("SWITCH", result.stdout)
        self.assertEqual(result.stdout.count("CASE "), 1, result.stdout)
        self.assertLess(elapsed, 4, result.stdout)

    def test_bus_error_stops_before_measurement_switch_or_next_case(self):
        # Listener removal can race with the producer's first get_caps call.
        # Repeat immediate aborts to cover the real interpipe caps lifetime bug,
        # rather than making startup abort artificially wait for negotiation.
        for _ in range(40):
            self.assert_stopped("error", "bus-error")

    def test_zero_output_stops_before_switch_or_next_case(self):
        self.assert_stopped("zero", "zero-output")

    def test_context_loss_diagnostic_is_latched(self):
        self.assert_stopped("context-loss", "native-diagnostic")

    def test_blocked_cleanup_has_a_hard_process_bound(self):
        result, elapsed = self.run_probe(injection="cleanup-timeout")
        self.assertEqual(result.returncode, 124, result.stdout)
        self.assertIn("WATCHDOG cleanup", result.stdout)
        self.assertNotIn("CLEANUP complete", result.stdout)
        self.assertNotIn("SWITCH", result.stdout)
        self.assertLess(elapsed, 8, result.stdout)

    def test_finite_case_can_repeat_in_one_process(self):
        result, _ = self.run_probe(mode="finite")
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertEqual(result.stdout.count("PASS finite probe"), 2, result.stdout)
        self.assertEqual(result.stdout.count("CLEANUP complete"), 2, result.stdout)
        self.assertNotIn("SWITCH", result.stdout)

    def test_invalid_case_is_rejected_before_pipeline_creation(self):
        result, _ = self.run_probe(mode="unsafe-matrix")
        self.assertEqual(result.returncode, 2, result.stdout)
        self.assertNotIn("CASE ", result.stdout)


unittest.main()
