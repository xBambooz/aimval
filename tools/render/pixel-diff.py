"""Pixel compare of two folders of same-named PNGs.

    python -I tools/render/pixel-diff.py <dirA> <dirB> [--diff-dir <dir>]

Prints per image: differing pixels, max and mean channel difference (0 to 255 scale), and the
largest connected-looking cluster is left to the eye through the optional amplified diff image.
"""
import sys
from pathlib import Path

import numpy as np
from PIL import Image


def main() -> int:
    args = sys.argv[1:]
    diff_dir = None
    if "--diff-dir" in args:
        index = args.index("--diff-dir")
        diff_dir = Path(args[index + 1])
        diff_dir.mkdir(parents=True, exist_ok=True)
        del args[index:index + 2]
    first, second = Path(args[0]), Path(args[1])
    worst = 0
    total_pixels = 0
    for path in sorted(first.glob("*.png")):
        other = second / path.name
        if not other.exists():
            print(f"{path.name}: missing in B")
            return 1
        a = np.asarray(Image.open(path).convert("RGB"), dtype=np.int16)
        b = np.asarray(Image.open(other).convert("RGB"), dtype=np.int16)
        if a.shape != b.shape:
            print(f"{path.name}: size {a.shape} vs {b.shape}")
            return 1
        delta = np.abs(a - b).max(axis=2)
        changed = int((delta > 0).sum())
        big = int((delta > 2).sum())
        worst = max(worst, int(delta.max()))
        total_pixels += changed
        print(f"{path.name}: changed {changed} of {delta.size}, over 2/255 {big}, "
              f"max {int(delta.max())}, mean {delta.mean():.5f}")
        if diff_dir is not None and changed:
            amplified = np.clip(delta * 64, 0, 255).astype(np.uint8)
            Image.fromarray(amplified).save(diff_dir / path.name)
    print(f"total changed pixels {total_pixels}, worst channel difference {worst}/255")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
