"""Offline, aligned SDR screenshot comparison. Requires Pillow; no process access.
Only ordinary reference screenshots and AimVal screenshots are accepted by policy.
This checks RGB/luminance error and global ROI SSIM, not native lighting parity.
"""
import argparse
import hashlib
import json
import math
from pathlib import Path
from statistics import fmean

def linear(x):
    x = x / 255.0
    return x / 12.92 if x <= 0.04045 else ((x + 0.055) / 1.055) ** 2.4

LUT = tuple(linear(i) for i in range(256))

def luma(pixel):
    r, g, b = (LUT[x] for x in pixel)
    return .2126*r + .7152*g + .0722*b

def compare(a, b):
    if len(a) != len(b) or not a:
        raise ValueError("nonempty equal-size ROIs required")
    n = len(a)
    rgb = fmean(abs(LUT[x]-LUT[y]) for p,q in zip(a,b) for x,y in zip(p,q))
    la, lb = list(map(luma,a)), list(map(luma,b))
    ma, mb = fmean(la), fmean(lb)
    va = fmean((x-ma)**2 for x in la)
    vb = fmean((x-mb)**2 for x in lb)
    cov = fmean((x-ma)*(y-mb) for x,y in zip(la,lb))
    # Single-window SSIM on the ROI, not spatial/local SSIM.
    ssim = ((2*ma*mb+.01**2)*(2*cov+.03**2))/((ma*ma+mb*mb+.01**2)*(va+vb+.03**2))
    return {"pixels":n,"linear_rgb_mae":rgb,
            "linear_luminance_mae":fmean(abs(x-y) for x,y in zip(la,lb)),
            "global_roi_ssim":ssim,
            "reference_clipped_fraction":sum(max(p)==255 for p in a)/n,
            "candidate_clipped_fraction":sum(max(p)==255 for p in b)/n}

def digest(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f,"sha256").hexdigest()

def run(manifest_path):
    from PIL import Image
    data=json.loads(manifest_path.read_text(encoding="utf-8"))
    if data.get("schema_version") != 1 or data.get("capture_color_space") != "sRGB SDR":
        raise ValueError("expected schema 1 and explicitly attested SDR sRGB")
    for key in ("reference_build","aimval_commit","settings","camera","reference_origin"):
        if not data.get(key):
            raise ValueError("missing "+key)
    if data["reference_origin"] != "ordinary_screenshot":
        raise ValueError("reference must be an ordinary screenshot")
    paths=[manifest_path.parent / data[k] for k in ("reference","baseline","candidate")]
    images=[]
    for path in paths:
        with Image.open(path) as im:
            if im.format != "PNG" or im.mode != "RGB" or im.width*im.height > 16_777_216:
                raise ValueError("only bounded RGB PNG files supported; no implicit conversion")
            if im.info.get("icc_profile"):
                raise ValueError("embedded ICC requires explicit offline normalization")
            images.append(im.copy())
    if len({im.size for im in images}) != 1:
        raise ValueError("image dimensions differ; no rescaling or automatic alignment")
    rois=data.get("rois",[])
    if not rois or len(rois)>100:
        raise ValueError("1-100 reviewed static ROIs required")
    out=[]
    for roi in rois:
        x0,y0,x1,y1=roi["rect"]
        w,h=images[0].size
        if not all(type(v) is int for v in (x0,y0,x1,y1)) or not (0<=x0<x1<=w and 0<=y0<y1<=h):
            raise ValueError("invalid ROI")
        a,b,c=[list(im.crop((x0,y0,x1,y1)).getdata()) for im in images]
        base,candidate=compare(a,b),compare(a,c)
        # Explicit local-review thresholds, not a claim about Valorant.
        limits=roi["limits"]
        mae,ssim=limits["max_luminance_mae"],limits["min_global_ssim"]
        if not all(isinstance(v,(int,float)) and math.isfinite(v) and 0<=v<=1 for v in (mae,ssim)):
            raise ValueError("invalid limits")
        passed=(candidate["linear_luminance_mae"]<=mae and candidate["global_roi_ssim"]>=ssim
                and candidate["linear_luminance_mae"]<=base["linear_luminance_mae"]+1e-9)
        out.append({"id":roi["id"],"rect":roi["rect"],"baseline":base,"candidate":candidate,"limits":limits,
                    "status":"PASS" if passed else "FAIL"})
    return {"schema_version":1,"status":"PASS" if all(x["status"]=="PASS" for x in out) else "FAIL",
            "scope":"offline aligned image metrics only; native shader/GPU/visibility gates not run",
            "manifest_sha256":digest(manifest_path),"image_sha256":[digest(p) for p in paths],"rois":out}

def main():
    p=argparse.ArgumentParser()
    p.add_argument("manifest",type=Path)
    p.add_argument("--out",type=Path,required=True)
    args=p.parse_args()
    report=run(args.manifest)
    with args.out.open("x",encoding="utf-8") as f:
        json.dump(report,f,indent=2,allow_nan=False)
    return 0 if report["status"]=="PASS" else 2

if __name__=="__main__":
    raise SystemExit(main())
