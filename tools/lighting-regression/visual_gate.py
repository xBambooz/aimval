"""Phase 07 offline visual gate. Private inputs only; no game process access."""
import hashlib
import json
import math
from pathlib import Path

import numpy as np
from PIL import Image
from skimage.color import rgb2lab, deltaE_ciede2000
from skimage.metrics import structural_similarity

LIMITS = dict(de50=3., de95=8., ssim=.95, luma=.03)
CLASSES = {"static", "edge", "alpha", "decal", "agent", "weapon", "vfx"}
# These IDs are a minimum matrix; the reviewer must expand remaining map coverage.
SCENES = ("ascent-a-main", "ascent-mid", "ascent-market", "ascent-b-main",
          "haven-a", "haven-c", "haven-garage", "haven-foliage",
          "other-map-holdout", "indoor-outdoor", "agent-pose", "weapon-pose")
HOLDOUTS = {"haven-foliage", "other-map-holdout"}

def require(condition, message):
    if not condition:
        raise ValueError(message)

def sha(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()

def load_json(path):
    def unique(pairs):
        out = {}
        for k, v in pairs:
            require(k not in out, "duplicate JSON key")
            out[k] = v
        return out
    return json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=unique,
                      parse_constant=lambda _: require(False, "nonfinite JSON"))

def evidence(root, entry):
    path = (root / entry["path"]).resolve()
    require(path.is_relative_to(root.resolve()) and path.is_file(), "missing/outside evidence")
    require(sha(path) == entry["sha256"], "evidence hash mismatch")
    return path

def png(path, mode, size):
    with Image.open(path) as im:
        require(im.format == "PNG" and im.mode == mode and im.size == tuple(size),
                "wrong PNG mode or dimensions")
        require(im.width * im.height <= 16777216, "image too large")
        require(not im.info.get("icc_profile") and not im.info.get("transparency"),
                "normalize color/alpha explicitly offline")
        if "gamma" in im.info:
            require(abs(im.info["gamma"] - .45455) < .001, "non-sRGB gamma")
        return np.asarray(im).copy()

def linear(rgb):
    return np.where(rgb <= .04045, rgb / 12.92, ((rgb + .055) / 1.055) ** 2.4)

def metrics(ref, image, mask):
    require(ref.shape == image.shape and ref.shape[:2] == mask.shape,
            "image/mask dimensions differ")
    require(mask.dtype == bool and min(mask.shape) >= 7 and mask.sum() >= 49,
            "insufficient ROI")
    a, b = ref.astype(np.float64)/255, image.astype(np.float64)/255
    la, lb = linear(a) @ [.2126, .7152, .0722], linear(b) @ [.2126, .7152, .0722]
    # Only windows entirely inside reviewed ROI contribute to local SSIM.
    from scipy.ndimage import binary_erosion
    core = binary_erosion(mask, structure=np.ones((7,7), bool))
    require(core.any(), "ROI has no complete 7x7 SSIM window")
    _, smap = structural_similarity(la, lb, data_range=1., win_size=7, full=True)
    de = deltaE_ciede2000(rgb2lab(a[mask]), rgb2lab(b[mask]))
    # Gradient error along edges whose endpoints both lie inside the mask.
    dx, dy = mask[:,1:] & mask[:,:-1], mask[1:,:] & mask[:-1,:]
    edge = np.concatenate((abs(np.diff(la,axis=1)-np.diff(lb,axis=1))[dx],
                           abs(np.diff(la,axis=0)-np.diff(lb,axis=0))[dy]))
    return dict(pixels=int(mask.sum()), de50=float(np.median(de)),
                de95=float(np.percentile(de,95)), ssim=float(smap[core].mean()),
                luma=float(abs(la-lb)[mask].mean()),
                reference_clipped=float((ref[mask].max(axis=1)==255).mean()),
                candidate_clipped=float((image[mask].max(axis=1)==255).mean()),
                edge_mae=float(edge.mean()))

def approved(m):
    return (m["de50"] <= LIMITS["de50"] and m["de95"] <= LIMITS["de95"]
            and m["ssim"] >= LIMITS["ssim"] and m["luma"] <= LIMITS["luma"])

def capture_case(root, case, suite):
    size = case["resolution"]
    require(size in ([1920,1080], [2560,1440]), "invalid resolution")
    require(case["scene"] in SCENES or case["scene"].startswith("map-"), "unknown scene")
    require(case["map"] and case["pose"], "map/pose missing")
    require(type(case["holdout"]) is bool, "holdout must be explicit")
    require(case["scene"] not in HOLDOUTS or case["holdout"], "holdout mislabeled")
    require(case["alignment_review"] == "PASS", "alignment not reviewed")
    require(case["visibility_review"] == "PASS", "visibility/VFX not approved")
    require(case["threshold_review"] == "PASS", "proposed thresholds not approved")
    camera = case["camera"]
    require(isinstance(camera["position"], list) and len(camera["position"]) == 3,
            "camera position missing")
    require(all(type(x) in (float,int) and math.isfinite(x) for x in
                camera["position"]+[camera["yaw"], camera["pitch"], camera["fov"]]),
            "invalid camera")
    require(0 < camera["fov"] < 180 and camera["projection"] == "perspective"
            and camera["coordinate_system"] and camera["fov_axis"] in ("horizontal","vertical"),
            "projection not documented")
    require(case["color_space"] == "sRGB SDR", "only normalized SDR sRGB")
    images = {}
    for role in ("reference","baseline","candidate"):
        item = case["captures"][role]
        require(item["camera"] == camera and item["resolution"] == size,
                "camera/resolution mismatch")
        require(item["color_space"] == case["color_space"] and item["color_path"],
                "capture color provenance missing")
        require(item["settings"] and item["asset_version"] and item["build"],
                "capture build/settings/assets missing")
        require(item["settings"] == suite["settings"][role]
                and item["asset_version"] == suite["assets"][role]
                and item["build"] == suite["builds"][role], "suite provenance mismatch")
        require(item["origin"] == ("ordinary_screenshot" if role=="reference"
                                   else "aimval_screenshot"), "wrong screenshot origin")
        images[role] = png(evidence(root,item), "RGB", size)
    seen, classes, result = set(), set(), []
    for roi in case["rois"]:
        kind = roi["class"]
        require(kind in CLASSES and roi["id"] not in seen, "bad/duplicate ROI")
        seen.add(roi["id"]); classes.add(kind)
        raw = png(evidence(root,roi["mask"]), "L", size)
        require(np.isin(raw,[0,255]).all(), "mask must be binary")
        mask = raw==255
        baseline = metrics(images["reference"], images["baseline"], mask)
        candidate = metrics(images["reference"], images["candidate"], mask)
        passed = (approved(candidate) and candidate["luma"] <= baseline["luma"]+1e-9
                  and candidate["edge_mae"] <= baseline["edge_mae"]+1e-9)
        result.append(dict(id=roi["id"], classification=kind, baseline=baseline,
                           candidate=candidate, status="PASS" if passed else "FAIL"))
    require("static" in classes, "static ROI missing")
    return result, classes
