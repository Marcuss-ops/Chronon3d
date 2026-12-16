#!/usr/bin/env python3
"""Validate a profile measurement JSON emitted by tools/measure_profile.sh."""

import argparse
import json
import math
import re
import sys
from datetime import datetime
from pathlib import Path


def fail(message: str) -> None:
    print(f"PROFILE_MEASUREMENT_INVALID: {message}", file=sys.stderr)
    raise SystemExit(1)


def finite_number(value, field: str):
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        fail(f"{field} must be a finite number")
    if not math.isfinite(float(value)) or value < 0:
        fail(f"{field} must be non-negative and finite")
    return value


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--profile", required=True)
    parser.add_argument("--sha", default="")
    parser.add_argument("--require-build", action="store_true")
    parser.add_argument("measurement")
    args = parser.parse_args()

    path = Path(args.measurement)
    if not path.is_file():
        fail(f"measurement file missing: {path}")
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        fail(f"invalid JSON: {exc}")
    if not isinstance(data, dict):
        fail("measurement root must be an object")

    if data.get("profile") != args.profile:
        fail(f"profile mismatch: {data.get('profile')!r} != {args.profile!r}")
    timestamp = data.get("timestamp")
    if not isinstance(timestamp, str) or not timestamp:
        fail("timestamp is empty")
    try:
        datetime.strptime(timestamp, "%Y-%m-%dT%H:%M:%SZ")
    except ValueError:
        fail(f"timestamp is not UTC ISO-8601: {timestamp!r}")

    git_sha = data.get("git_sha")
    if not isinstance(git_sha, str) or not re.fullmatch(r"[0-9a-f]{40}", git_sha):
        fail(f"git_sha is missing or not a 40-hex SHA: {git_sha!r}")
    if args.sha and git_sha != args.sha:
        fail(f"git_sha {git_sha} does not match expected SHA {args.sha}")

    configure_status = data.get("configure_status")
    if configure_status not in ("ok", "failed"):
        fail(f"configure_status is invalid: {configure_status!r}")
    finite_number(data.get("configure_sec"), "configure_sec")
    deps_count = data.get("deps_count")
    if isinstance(deps_count, bool) or not isinstance(deps_count, int) or deps_count < 0:
        fail(f"deps_count must be a non-negative integer: {deps_count!r}")

    build_status = data.get("build_status")
    if build_status not in ("ok", "skipped", "failed"):
        fail(f"build_status is invalid: {build_status!r}")
    build_sec = data.get("build_sec")
    if build_status in ("ok", "failed"):
        finite_number(build_sec, "build_sec")
    elif build_sec is not None:
        fail("build_sec must be null when build is skipped")

    binaries = data.get("binaries")
    if not isinstance(binaries, dict):
        fail("binaries must be an object")
    nonzero = 0
    for name, size in binaries.items():
        if not isinstance(name, str) or not name:
            fail("binaries contains an empty target name")
        finite_number(size, f"binaries.{name}")
        if size > 0:
            nonzero += 1

    if args.require_build:
        if configure_status != "ok":
            fail("configure did not succeed on a build-required profile")
        if build_status != "ok":
            fail(f"build_status must be ok, got {build_status!r}")
        if nonzero == 0:
            fail("no non-empty binary was measured on a build-required profile")
    elif build_status == "ok" and nonzero == 0:
        fail("build succeeded but no non-empty binary was measured")

    print(
        "PROFILE_MEASUREMENT_VALID: "
        f"profile={args.profile} sha={git_sha} configure={configure_status} "
        f"build={build_status} binaries={len(binaries)}"
    )


if __name__ == "__main__":
    main()
