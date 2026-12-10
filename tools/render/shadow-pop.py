"""Shadow pop analysis for frame_*.png sequences (docs/SPEC_C_WIP.md, C1).

  python tools/render/shadow-pop.py series <dir> [--crop x0,y0,x1,y1] [--json out.json] [--png out.png]
  python tools/render/shadow-pop.py pair <base_dir> <variant_dir> [--crop ...] [--png out.png]
  python tools/render/shadow-pop.py contrib <noshadow_dir> <variant_dir> [<variant_dir> ...] [--crop ...] [--png out.png]
  python tools/render/shadow-pop.py reduce <dir> --crop x0,y0,x1,y1 [--keep-every N]
  python tools/render/shadow-pop.py overlay <out.png> <label=dir> [<label=dir> ...] [--crop ...]

series: per frame mean luma, shadow coverage (share of crop pixels darker than an Otsu threshold taken
from the first frame), the step change between consecutive frames, and a transient score: how far a
step sits above the median of its neighbours. Smooth walking gives a flat series; a shadow that
vanishes for a few frames and returns gives a coverage dip and a pair of transient spikes.
pair: per frame mean abs luma difference between two runs of the same deterministic path, so a
switch that changes the picture shows exactly which frames it changes.
contrib: the shadow contribution of each run, mean luma of (no shadow frame minus run frame) per frame, and
its transient score (how far a frame sits from the median of its neighbours). Camera motion moves both
images alike, so a smooth contribution that jumps for a few frames is a shadow pop.
reduce: replace each frame_*.png with its crop (same name) and move every Nth full frame to <dir>/full.
overlay: coverage and step series of several runs in one plot (no matplotlib needed).
"""
import argparse
import glob
import json
import os
import statistics

import numpy as np
from PIL import Image, ImageDraw


def parse_crop(text):
    if not text:
        return None
    x0, y0, x1, y1 = (int(v) for v in text.split(","))
    return (x0, y0, x1, y1)


def luma(path, crop):
    image = Image.open(path).convert("RGB")
    if crop:
        image = image.crop(crop)
    rgb = np.asarray(image, dtype=np.float32)
    return rgb[..., 0] * 0.299 + rgb[..., 1] * 0.587 + rgb[..., 2] * 0.114


def frames_of(folder):
    files = sorted(glob.glob(os.path.join(folder, "frame_*.png")))
    if len(files) < 7:
        raise SystemExit(f"need at least 7 frame_*.png in {folder}")
    return files


def otsu(values):
    histogram, edges = np.histogram(values, bins=64, range=(0, 255))
    total = histogram.sum()
    best, threshold = -1.0, 128.0
    weight_b, sum_b = 0.0, 0.0
    centers = (edges[:-1] + edges[1:]) / 2
    sum_all = float((histogram * centers).sum())
    for count, center in zip(histogram, centers):
        weight_b += count
        if weight_b == 0:
            continue
        weight_f = total - weight_b
        if weight_f == 0:
            break
        sum_b += count * center
        mean_b = sum_b / weight_b
        mean_f = (sum_all - sum_b) / weight_f
        between = weight_b * weight_f * (mean_b - mean_f) ** 2
        if between > best:
            best, threshold = between, center
    return float(threshold)


def local_median(values, index, radius=3):
    low, high = max(0, index - radius), min(len(values), index + radius + 1)
    neighbours = [v for i, v in enumerate(values[low:high], low) if i != index]
    return statistics.median(neighbours)


def series_of(folder, crop):
    files = frames_of(folder)
    # Realtime captures start and end with static frames (loading, idle); keep the moving part.
    lumas = [luma(path, crop) for path in files]
    moving = [i for i in range(1, len(lumas)) if float(np.mean(np.abs(lumas[i] - lumas[i - 1]))) > 0.3]
    if len(moving) >= 7:
        # The last cluster of moving frames (gaps of up to 4 frames) is the walk.
        start = moving[-1]
        for index in reversed(moving[:-1]):
            if start - index > 4:
                break
            start = index
        files = files[start - 1:moving[-1] + 1]
        lumas = lumas[start - 1:moving[-1] + 1]
    first = lumas[len(lumas) // 2]
    threshold = otsu(first.ravel())
    means, coverage, steps = [], [], []
    previous = None
    for current in lumas:
        means.append(float(current.mean()))
        coverage.append(float((current < threshold).mean()))
        if previous is not None:
            steps.append(float(np.mean(np.abs(current - previous))))
        previous = current
    transient = [abs(steps[i] - local_median(steps, i)) for i in range(len(steps))]
    cover_dev = [abs(coverage[i] - local_median(coverage, i)) for i in range(len(coverage))]
    median_step = statistics.median(steps)
    return {
        "dir": folder,
        "frames": len(files),
        "threshold": round(threshold, 1),
        "step_median": round(median_step, 4),
        "step_max": round(max(steps), 4),
        "transient_max": round(max(transient), 4),
        "transient_over_3x_median": sum(t > 3 * median_step for t in transient),
        "coverage_min": round(min(coverage), 4),
        "coverage_max": round(max(coverage), 4),
        "coverage_dev_max": round(max(cover_dev), 5),
        "coverage_dev_over_0_01": sum(d > 0.01 for d in cover_dev),
        "mean_luma": [round(v, 3) for v in means],
        "coverage": [round(v, 5) for v in coverage],
        "steps": [round(v, 4) for v in steps],
        "transient": [round(v, 4) for v in transient],
    }


COLORS = [(31, 119, 180), (214, 39, 40), (44, 160, 44), (255, 127, 14), (148, 103, 189),
          (140, 86, 75), (227, 119, 194)]


def plot(path, panels, labels):
    width, height, margin = 1200, 230, 46
    image = Image.new("RGB", (width, height * len(panels) + 30), (255, 255, 255))
    draw = ImageDraw.Draw(image)
    for p, (title, rows) in enumerate(panels):
        top = p * height + 24
        draw.text((margin, top - 16), title, fill=(0, 0, 0))
        everything = [v for row in rows for v in row]
        low, high = min(everything), max(everything)
        if high - low < 1e-9:
            high = low + 1e-9
        draw.rectangle((margin, top, width - 10, top + height - 40), outline=(160, 160, 160))
        draw.text((2, top), f"{high:.4g}", fill=(80, 80, 80))
        draw.text((2, top + height - 52), f"{low:.4g}", fill=(80, 80, 80))
        for index, row in enumerate(rows):
            color = COLORS[index % len(COLORS)]
            count = max(1, len(row) - 1)
            points = [(margin + (width - margin - 10) * i / count,
                       top + (height - 40) * (1 - (v - low) / (high - low))) for i, v in enumerate(row)]
            draw.line(points, fill=color, width=1)
            if p == 0 and index < len(labels):
                draw.text((margin + 6 + 150 * index, top + 4), labels[index], fill=color)
    image.save(path)


def cmd_series(args):
    result = series_of(args.dir, parse_crop(args.crop))
    if args.json:
        with open(args.json, "w") as handle:
            json.dump(result, handle)
    shown = {k: v for k, v in result.items() if not isinstance(v, list)}
    print(json.dumps(shown))
    if args.png:
        plot(args.png, [("shadow coverage", [result["coverage"]]),
                        ("mean abs luma step", [result["steps"]]),
                        ("transient score", [result["transient"]])], [os.path.basename(args.dir)])


def cmd_pair(args):
    crop = parse_crop(args.crop)
    a, b = frames_of(args.base), frames_of(args.variant)
    count = min(len(a), len(b))
    diffs = [float(np.mean(np.abs(luma(a[i], crop) - luma(b[i], crop)))) for i in range(count)]
    changed = [i for i, d in enumerate(diffs) if d > 0.01]
    print(json.dumps({"frames": count, "diff_mean": round(statistics.fmean(diffs), 5),
                      "diff_max": round(max(diffs), 5), "frames_over_0_01": len(changed),
                      "first_changed": changed[:10], "series": [round(d, 4) for d in diffs]}))
    if args.png:
        plot(args.png, [("mean abs luma difference per frame", [diffs])], [])


def contribution_of(off_files, run_files, crop, bright=3.0):
    values, covers = [], []
    for off, run in zip(off_files, run_files):
        diff = luma(off, crop) - luma(run, crop)
        values.append(float(diff.mean()))
        covers.append(float((diff > bright).mean()))
    transient = [abs(values[i] - local_median(values, i)) for i in range(len(values))]
    cover_dev = [abs(covers[i] - local_median(covers, i)) for i in range(len(covers))]
    return values, covers, transient, cover_dev


def cmd_contrib(args):
    crop = parse_crop(args.crop)
    off = frames_of(args.off)
    panels = [[], [], []]
    labels = []
    for folder in args.runs:
        run = frames_of(folder)
        values, covers, transient, cover_dev = contribution_of(off, run, crop)
        labels.append(os.path.basename(folder.rstrip("/\\")))
        panels[0].append(covers)
        panels[1].append(values)
        panels[2].append(cover_dev)
        spread = statistics.median(transient) or 1e-9
        print(json.dumps({
            "run": folder, "frames": len(values),
            "contrib_mean": round(statistics.fmean(values), 4),
            "contrib_min": round(min(values), 4), "contrib_max": round(max(values), 4),
            "cover_min": round(min(covers), 5), "cover_max": round(max(covers), 5),
            "cover_dev_max": round(max(cover_dev), 5),
            "cover_dev_over_0_005": sum(d > 0.005 for d in cover_dev),
            "contrib_transient_max": round(max(transient), 4),
            "contrib_transient_median": round(spread, 5),
            "worst_frames": sorted(range(len(cover_dev)), key=lambda i: -cover_dev[i])[:5]}))
    if args.png:
        plot(args.png, [("share of crop darkened by shadows", panels[0]),
                        ("mean shadow darkening (luma)", panels[1]),
                        ("coverage deviation from neighbours", panels[2])], labels)


def cmd_reduce(args):
    crop = parse_crop(args.crop)
    full = os.path.join(args.dir, "full")
    os.makedirs(full, exist_ok=True)
    for index, path in enumerate(frames_of(args.dir)):
        image = Image.open(path)
        if args.keep_every and index % args.keep_every == 0:
            image.save(os.path.join(full, os.path.basename(path)))
        image.crop(crop).save(path)


def cmd_overlay(args):
    crop = parse_crop(args.crop)
    labels, results = [], []
    for item in args.runs:
        label, folder = item.split("=", 1)
        labels.append(label)
        results.append(series_of(folder, crop))
    plot(args.out, [("shadow coverage", [r["coverage"] for r in results]),
                    ("mean abs luma step", [r["steps"] for r in results]),
                    ("transient score", [r["transient"] for r in results])], labels)
    for label, r in zip(labels, results):
        print(json.dumps({"label": label, **{k: v for k, v in r.items() if not isinstance(v, list)}}))


def main():
    parser = argparse.ArgumentParser()
    sub = parser.add_subparsers(dest="command", required=True)
    series = sub.add_parser("series")
    series.add_argument("dir")
    series.add_argument("--crop")
    series.add_argument("--json")
    series.add_argument("--png")
    pair = sub.add_parser("pair")
    pair.add_argument("base")
    pair.add_argument("variant")
    pair.add_argument("--crop")
    pair.add_argument("--png")
    contrib = sub.add_parser("contrib")
    contrib.add_argument("off")
    contrib.add_argument("runs", nargs="+")
    contrib.add_argument("--crop")
    contrib.add_argument("--png")
    reduce = sub.add_parser("reduce")
    reduce.add_argument("dir")
    reduce.add_argument("--crop", required=True)
    reduce.add_argument("--keep-every", type=int, default=0)
    overlay = sub.add_parser("overlay")
    overlay.add_argument("out")
    overlay.add_argument("runs", nargs="+")
    overlay.add_argument("--crop")
    args = parser.parse_args()
    {"series": cmd_series, "pair": cmd_pair, "overlay": cmd_overlay,
     "reduce": cmd_reduce, "contrib": cmd_contrib}[args.command](args)


if __name__ == "__main__":
    main()
