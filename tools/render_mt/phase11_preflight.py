#!/usr/bin/env python3
"""Phase 11 local preflight: independent CMake fixtures and Python tools.

Never installs stages, starts the game, changes settings, or authorizes acceptance.
Run from a developer terminal with C++20 compiler, CMake >= 3.25 and Python.
"""
import argparse
import json
import re
import subprocess
import sys
from pathlib import Path

SUITES = (
    "render_mt", "render_mt_jobs", "render_mt_visibility", "render_mt_packets",
    "render_mt_pose", "render_mt_vfx", "render_mt_deferred",
    "render_mt_coordinator", "render_mt_pacing",
)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True,
                        help="New local directory for build trees, logs and report")
    parser.add_argument("--generator", help="Optional CMake generator, e.g. Ninja")
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    root = Path(__file__).resolve().parents[2]
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    report = {"schema_version": 1, "kind": "local_preflight", "source_sha": None,
              "native_acceptance": "BLOCKED", "activation": "BLOCKED", "checks": {}}

    def run(label, command, timeout=900):
        log = output / (label + ".log")
        print(label, flush=True)
        try:
            proc = subprocess.run(command, cwd=root, stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT, timeout=timeout, check=False)
            raw = proc.stdout
            log.write_bytes(raw)
            text = raw.decode("utf-8", errors="replace")
            status = "PASS" if proc.returncode == 0 else "FAIL"
            if label.endswith(".ctest") and status == "PASS" and (
                re.search(r"(?i)\b(skipped|not run|disabled)\b", text)
                or not re.search(r"\b[1-9][0-9]* tests? out of [1-9][0-9]*\b", text)
                and not re.search(r"0 tests failed out of [1-9][0-9]*", text)
            ):
                status = "BLOCKED"
            result = {"status": status, "returncode": proc.returncode,
                      "command": command, "log": log.name}
        except (OSError, subprocess.TimeoutExpired) as exc:
            partial = getattr(exc, "stdout", None) or b""
            log.write_bytes(partial + ("\n" + str(exc)).encode("utf-8", errors="replace"))
            result = {"status": "BLOCKED", "command": command, "log": log.name,
                      "reason": str(exc)}
        report["checks"][label] = result
        (output / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        return result["status"]

    if run("git-head", ["git", "rev-parse", "HEAD"]) != "PASS":
        return 2
    report["source_sha"] = (output / "git-head.log").read_text().strip()
    run("git-status", ["git", "status", "--porcelain"])
    run("python", [sys.executable, "-m", "unittest", "discover", "-s",
                   "tools/render_mt", "-p", "test_*.py", "-v"])
    for suite in SUITES:
        src = root / "apps" / "tests" / suite
        build = output / suite
        configure = ["cmake", "-S", str(src), "-B", str(build), "-DCMAKE_BUILD_TYPE=Release"]
        if args.generator:
            configure += ["-G", args.generator]
        if run(suite + ".configure", configure) != "PASS":
            continue
        if run(suite + ".build", ["cmake", "--build", str(build), "--config",
                                 "Release", "--parallel", str(args.jobs)]) != "PASS":
            continue
        run(suite + ".ctest", ["ctest", "--test-dir", str(build), "-C", "Release",
                              "--output-on-failure", "--no-tests=error"])
    expected = {"python", *(suite + ".ctest" for suite in SUITES)}
    outcomes = [x["status"] for x in report["checks"].values()]
    if "FAIL" in outcomes:
        report["preflight"] = "FAIL"
    elif "BLOCKED" in outcomes or not expected <= report["checks"].keys():
        report["preflight"] = "BLOCKED"
    else:
        report["preflight"] = "PASS"
    (output / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({"preflight": report["preflight"], "native_acceptance": "BLOCKED",
                      "report": str(output / "report.json")}, indent=2))
    return {"PASS": 0, "FAIL": 1, "BLOCKED": 2}[report["preflight"]]


if __name__ == "__main__":
    raise SystemExit(main())
