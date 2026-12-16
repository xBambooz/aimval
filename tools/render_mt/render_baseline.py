#!/usr/bin/env python3
"""Render baseline v1: run a repeatable frame-limited native capture or analyze it.
No synthetic fixtures are treated as native evidence.
"""
import argparse
import csv
import hashlib
import json
import math
import os
from pathlib import Path
import statistics
import subprocess
import sys

SCHEMA = 1

def positive(x):
    return isinstance(x, (int, float)) and not isinstance(x, bool) and math.isfinite(x) and x > 0

def summarize(values):
    if not values or not all(positive(x) for x in values):
        return None
    v = sorted(values)
    def p(q):
        return v[math.ceil(q * len(v)) - 1]
    mean = statistics.fmean(v)
    slow = statistics.fmean(v[-max(1, math.ceil(len(v) * .01)):])
    return dict(median_ms=statistics.median(v), p95_ms=p(.95), p99_ms=p(.99),
                p99_9_ms=p(.999), mean_ms=mean, mean_fps=1000/mean,
                one_percent_low_fps=1000/slow)

def analyze(report, warmup, duration):
    if not math.isfinite(warmup) or warmup < 0 or not positive(duration):
        raise ValueError("invalid warmup or duration")
    b = report["render_baseline"]
    if b["schema_version"] != SCHEMA or b["dropped_records"] != 0:
        raise ValueError("unsupported schema or truncated capture")
    elapsed = 0.
    last = None
    selected = []
    invalid = {}
    for row in b["frames"]:
        frame = row["frame_id"]
        if not isinstance(frame, int) or isinstance(frame, bool) or frame <= 0 or (last is not None and frame <= last):
            raise ValueError("unordered or invalid frame ID")
        gap = last is not None and frame != last + 1
        last = frame
        value = row["frame_time_ms"]
        reason = row["invalid_reason"]
        if gap:
            reason = reason or "frame_id_gap"
        if not positive(value):
            reason = reason or "invalid_interval"
        # Use only observed intervals to advance the window; invalid intervals
        # with known duration still consume time. Unknown time is a coverage gap.
        start = elapsed
        if positive(value):
            elapsed += value / 1000.
        if start < warmup or start >= warmup + duration:
            continue
        if reason:
            invalid[reason] = invalid.get(reason, 0) + 1
        selected.append(dict(row, invalid_reason=reason))
    valid = [r["frame_time_ms"] for r in selected if not r["invalid_reason"]]
    metrics = summarize(valid)
    complete = elapsed >= warmup + duration and metrics is not None and not invalid
    return dict(schema_version=SCHEMA, kind=b["kind"], scene=b.get("scene"),
                warmup_s=warmup, requested_duration_s=duration, observed_s=elapsed,
                complete=complete, valid_frames=len(valid), invalid_reasons=invalid,
                metrics=metrics, frames=selected)

def dump(path, value):
    path.write_text(json.dumps(value, indent=2, allow_nan=False) + "\n", encoding="utf-8")

def csv_rows(path, result):
    fields = ["frame_id", "frame_time_ms", "invalid_reason"]
    fields += sorted({k for row in result["frames"] for k in row if k not in fields and k != "steps"})
    with path.open("w", newline="", encoding="utf-8") as f:
        writer = csv.DictWriter(f, fieldnames=fields, extrasaction="ignore")
        writer.writeheader()
        writer.writerows(result["frames"])

def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

def capture(args):
    if args.frames < 2 or args.runs < 1 or args.frames > 65536:
        raise ValueError("frame budget must be 2..65536; runs must be positive")
    if not args.settings.is_file():
        raise ValueError("settings snapshot file required")
    common = args.client_args
    if common and common[0] == "--":
        common = common[1:]
    forbidden = {"--frames", "--out", "--latency-report", "--bench", "--shot",
                 "--verify-pvs", "--smoke", "--play-test-fixed-step", "--render-mt"}
    if any(x in forbidden for x in common):
        raise ValueError("use real-time frame-loop args; capture tool owns frames/output/render-mt")
    if args.candidate_arg and (len(args.candidate_arg) != 2 or
                               args.candidate_arg[0] != "--render-mt"):
        raise ValueError("candidate args must be exactly --render-mt MODE:MASK")
    settings_hash = sha(args.settings)
    args.output.mkdir(parents=True, exist_ok=False)
    manifest = dict(schema_version=SCHEMA, kind="native_capture_unverified",
                    scene=args.scene, settings_sha256=settings_hash,
                    hardware=args.hardware, driver=args.driver, build_sha=args.build_sha,
                    executable_sha256=sha(args.exe), common_args=common,
                    candidate_args=args.candidate_arg, warmup_s=args.warmup,
                    duration_s=args.duration, frame_budget=args.frames, runs=args.runs)
    dump(args.output / "manifest.json", manifest)
    for i in range(args.runs):
        raw = (args.output / f"run-{i+1}.raw.json").resolve()
        command = [str(args.exe.resolve()), *common, *args.candidate_arg,
                   "--frames", str(args.frames), "--latency-report", "--out", str(raw)]
        env = dict(os.environ, AIMVAL_RENDER_BASELINE="1")
        subprocess.run(command, env=env, check=True, timeout=args.timeout)
        report = json.loads(raw.read_text(encoding="utf-8"))
        if sha(args.settings) != settings_hash:
            raise ValueError("settings snapshot changed")
        result = analyze(report, args.warmup, args.duration)
        result["effective"] = {k: report.get(k) for k in ("pipeline", "lag", "present")}
        result["effective"]["reflex"] = {k: report.get("reflex", {}).get(k)
                                           for k in ("requested", "effective", "cap_fps")}
        dump(args.output / f"run-{i+1}.json", result)
        csv_rows(args.output / f"run-{i+1}.csv", result)
        if not result["complete"]:
            raise ValueError("incomplete window or invalid frames; inspect raw capture")

def compare(base, candidate):
    def read(root):
        manifest = json.loads((root / "manifest.json").read_text(encoding="utf-8"))
        runs = [json.loads((root / f"run-{i+1}.json").read_text(encoding="utf-8"))
                for i in range(manifest["runs"])]
        if not runs or any(not r["complete"] or r["kind"] != "native_capture_unverified" for r in runs):
            raise ValueError("comparison requires complete native capture reports")
        return manifest, runs
    a, ar = read(base)
    b, br = read(candidate)
    for k in ("schema_version", "scene", "settings_sha256", "hardware", "driver", "common_args",
              "warmup_s", "duration_s", "frame_budget", "runs"):
        if a[k] != b[k]:
            raise ValueError("mismatched capture metadata: " + k)
    expected = ar[0]["effective"]
    if any(r["effective"] != expected or r["scene"] != ar[0]["scene"] for r in ar+br):
        raise ValueError("effective runtime settings or scene changed")
    def med(runs):
        return {k: statistics.median(r["metrics"][k] for r in runs) for k in runs[0]["metrics"]}
    return dict(schema_version=SCHEMA, baseline=med(ar), candidate=med(br),
                caveat="Median of run metrics; no latency or visual parity inference.")

def main():
    p = argparse.ArgumentParser(description=__doc__)
    sub = p.add_subparsers(dest="mode", required=True)
    c = sub.add_parser("capture")
    c.add_argument("--exe", type=Path, required=True)
    c.add_argument("--output", type=Path, required=True)
    c.add_argument("--settings", type=Path, required=True)
    for name in ("scene", "hardware", "driver", "build-sha"):
        c.add_argument("--"+name, required=True)
    c.add_argument("--warmup", type=float, default=3)
    c.add_argument("--duration", type=float, default=10)
    c.add_argument("--frames", type=int, default=20000)
    c.add_argument("--runs", type=int, default=3)
    c.add_argument("--timeout", type=float, default=180)
    c.add_argument("--candidate-arg", action="append", default=[])
    c.add_argument("client_args", nargs=argparse.REMAINDER)
    a = sub.add_parser("analyze")
    a.add_argument("raw", type=Path)
    a.add_argument("--warmup", type=float, default=3)
    a.add_argument("--duration", type=float, default=10)
    a.add_argument("--output", type=Path, required=True)
    m = sub.add_parser("compare")
    m.add_argument("baseline", type=Path)
    m.add_argument("candidate", type=Path)
    args = p.parse_args()
    if args.mode == "capture":
        capture(args)
    elif args.mode == "analyze":
        result = analyze(json.loads(args.raw.read_text(encoding="utf-8")), args.warmup, args.duration)
        dump(args.output, result)
        csv_rows(args.output.with_suffix(".csv"), result)
        if not result["complete"]:
            return 2
    else:
        print(json.dumps(compare(args.baseline, args.candidate), indent=2, allow_nan=False))
    return 0

if __name__ == "__main__":
    try:
        sys.exit(main())
    except (ValueError, KeyError, OSError, subprocess.SubprocessError) as e:
        print(f"baseline: {e}", file=sys.stderr)
        sys.exit(2)
