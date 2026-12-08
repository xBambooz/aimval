"""Near camera flicker analysis (docs/NEAR_CAMERA_FLICKER_SPEC.md).

  python tools/render/near-flicker.py trace <camera-trace.csv> [--from-frame N]
  python tools/render/near-flicker.py frames <dir> [--crop x0,y0,x1,y1] [--json out.json]
  python tools/render/near-flicker.py pair <dir_on> <dir_off> [--crop x0,y0,x1,y1]

trace: per-frame eye step while the --auto-walk is held (AIMVAL_CAMERA_TRACE CSV).
frames: mean abs luma change between consecutive frame_*.png, with the spike ratio
(largest step over the median step). Smooth motion gives a flat series; a pop or a judder
gives steps far above the median.
pair: the per-frame contribution of one feature (frames rendered with and without it) and how
much that contribution changes between consecutive frames. A stable feature changes little.
"""
import argparse
import csv
import glob
import json
import math
import os
import statistics

import numpy as np
from PIL import Image


def luma(path, crop):
    image = Image.open(path).convert("RGB")
    if crop:
        image = image.crop(crop)
    rgb = np.asarray(image, dtype=np.float32)
    return rgb[..., 0] * 0.299 + rgb[..., 1] * 0.587 + rgb[..., 2] * 0.114


def frames_of(folder):
    files = sorted(glob.glob(os.path.join(folder, "frame_*.png")))
    if len(files) < 3:
        raise SystemExit(f"need at least 3 frame_*.png in {folder}")
    return files


def summary(values):
    median = statistics.median(values)
    return {
        "count": len(values),
        "mean": round(statistics.fmean(values), 4),
        "median": round(median, 4),
        "max": round(max(values), 4),
        "min": round(min(values), 4),
        "spike_ratio": round(max(values) / median, 3) if median > 0 else None,
        "over_2x_median": sum(v > 2 * median for v in values),
        "cv": round(statistics.pstdev(values) / statistics.fmean(values), 3)
        if statistics.fmean(values) > 0 else None,
    }


def parse_crop(text):
    if not text:
        return None
    x0, y0, x1, y1 = (int(v) for v in text.split(","))
    return (x0, y0, x1, y1)


def cmd_trace(args):
    rows = []
    with open(args.csv, newline="") as handle:
        for row in csv.DictReader(handle):
            rows.append(row)
    walk = [r for r in rows if r["walking"] == "1" and int(r["frame"]) >= args.from_frame]
    if len(walk) < 3:
        raise SystemExit("fewer than 3 walking frames in the trace")
    # Skip the first 0.3 s so the run is at full speed.
    t0 = float(walk[0]["seconds"])
    walk = [r for r in walk if float(r["seconds"]) - t0 >= 0.3]
    steps, speeds, dts = [], [], []
    for a, b in zip(walk, walk[1:]):
        d = math.dist([float(a[k]) for k in "xyz"], [float(b[k]) for k in "xyz"])
        dt = float(b["seconds"]) - float(a["seconds"])
        steps.append(d)
        dts.append(dt)
        speeds.append(d / dt if dt > 0 else 0)
    zero = sum(s < 1e-4 for s in steps)
    result = {
        "frames": len(walk),
        "fps": round(len(dts) / sum(dts), 1),
        "step_cm": {k: (round(v * 100, 3) if isinstance(v, float) else v)
                    for k, v in summary(steps).items() if k in ("mean", "median", "max", "min")},
        "step_cv": summary(steps)["cv"],
        "zero_steps": zero,
        "zero_step_share": round(zero / len(steps), 3),
        "speed_m_s": round(statistics.fmean(speeds), 3),
        "speed_cv": round(statistics.pstdev(speeds) / statistics.fmean(speeds), 3),
        "first_steps_cm": [round(s * 100, 2) for s in steps[:24]],
    }
    print(json.dumps(result, indent=1))


def cmd_frames(args):
    crop = parse_crop(args.crop)
    files = frames_of(args.dir)
    previous = luma(files[0], crop)
    diffs = []
    for path in files[1:]:
        current = luma(path, crop)
        diffs.append(float(np.mean(np.abs(current - previous))))
        previous = current
    result = summary(diffs)
    result["dir"] = args.dir
    result["series"] = [round(d, 3) for d in diffs]
    text = json.dumps(result)
    if args.json:
        with open(args.json, "w") as handle:
            handle.write(text)
    shown = dict(result)
    shown["series"] = shown["series"][:40]
    print(json.dumps(shown))


def cmd_pair(args):
    crop = parse_crop(args.crop)
    on, off = frames_of(args.on), frames_of(args.off)
    count = min(len(on), len(off))
    previous = None
    contribution, change = [], []
    for i in range(count):
        delta = luma(on[i], crop) - luma(off[i], crop)
        contribution.append(float(np.mean(np.abs(delta))))
        if previous is not None:
            change.append(float(np.mean(np.abs(delta - previous))))
        previous = delta
    print(json.dumps({"contribution": summary(contribution), "contribution_change": summary(change),
                      "change_series": [round(c, 3) for c in change[:40]]}))


def main():
    parser = argparse.ArgumentParser()
    sub = parser.add_subparsers(dest="command", required=True)
    trace = sub.add_parser("trace")
    trace.add_argument("csv")
    trace.add_argument("--from-frame", type=int, default=0)
    frames = sub.add_parser("frames")
    frames.add_argument("dir")
    frames.add_argument("--crop")
    frames.add_argument("--json")
    pair = sub.add_parser("pair")
    pair.add_argument("on")
    pair.add_argument("off")
    pair.add_argument("--crop")
    args = parser.parse_args()
    {"trace": cmd_trace, "frames": cmd_frames, "pair": cmd_pair}[args.command](args)


if __name__ == "__main__":
    main()
