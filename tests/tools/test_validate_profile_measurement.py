#!/usr/bin/env python3
"""Fixture tests for tools/validate_profile_measurement.py (no network/build)."""

import json
import math
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
VALIDATOR = ROOT / "tools" / "validate_profile_measurement.py"
SHA = "d7c4ff1489684e6c1edd604a74ffc26670612f97"


def valid_payload():
    return {
        "profile": "linux-profile-video",
        "timestamp": "2026-12-16T12:00:00Z",
        "git_sha": SHA,
        "configure_status": "ok",
        "configure_sec": 12,
        "deps_count": 7,
        "build_status": "ok",
        "build_sec": 34,
        "binaries": {
            "chronon3d_sdk_impl.a": 1000,
            "chronon3d_cli": 2000,
            "chronon3d_tests_fast": 3000,
        },
    }


class ValidateProfileMeasurementTests(unittest.TestCase):
    def run_validator(self, payload, *extra, raw=None):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "profile-measurement.json"
            if raw is not None:
                path.write_text(raw, encoding="utf-8")
            else:
                path.write_text(json.dumps(payload), encoding="utf-8")
            cmd = [
                sys.executable,
                str(VALIDATOR),
                "--profile",
                "linux-profile-video",
                "--sha",
                SHA,
                *extra,
                str(path),
            ]
            return subprocess.run(cmd, text=True, capture_output=True, check=False)

    def test_valid_measurement_passes(self):
        result = self.run_validator(valid_payload(), "--require-build")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("PROFILE_MEASUREMENT_VALID", result.stdout)

    def test_missing_sha_or_wrong_sha_fails(self):
        payload = valid_payload()
        payload["git_sha"] = ""
        self.assertNotEqual(self.run_validator(payload).returncode, 0)
        payload = valid_payload()
        payload["git_sha"] = "0" * 40
        self.assertNotEqual(self.run_validator(payload).returncode, 0)

    def test_non_finite_or_string_metrics_fail(self):
        payload = valid_payload()
        payload["configure_sec"] = math.nan
        self.assertNotEqual(self.run_validator(payload).returncode, 0)
        payload = valid_payload()
        payload["binaries"]["chronon3d_cli"] = "2000"
        self.assertNotEqual(self.run_validator(payload).returncode, 0)
        self.assertNotEqual(
            self.run_validator(
                valid_payload(),
                raw='{"profile":"linux-profile-video","configure_sec":NaN}',
            ).returncode,
            0,
        )

    def test_failed_or_empty_build_rejected_when_build_required(self):
        payload = valid_payload()
        payload["build_status"] = "failed"
        self.assertNotEqual(
            self.run_validator(payload, "--require-build").returncode, 0
        )
        payload = valid_payload()
        payload["binaries"] = {}
        self.assertNotEqual(
            self.run_validator(payload, "--require-build").returncode, 0
        )

    def test_configure_failure_payload_is_valid_without_build(self):
        payload = valid_payload()
        payload.update(
            {
                "configure_status": "failed",
                "build_status": "skipped",
                "build_sec": None,
                "binaries": {},
            }
        )
        result = self.run_validator(payload)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertNotEqual(
            self.run_validator(payload, "--require-build").returncode, 0
        )


if __name__ == "__main__":
    unittest.main()
