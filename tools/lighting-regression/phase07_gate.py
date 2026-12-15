"""Aggregate Phase 07 evidence. This is an offline gate, not a capture driver."""
import argparse
import hashlib
import json
import math
import re
import sys
from pathlib import Path
import numpy as np
from visual_gate import (SCENES, CLASSES, LIMITS, capture_case, evidence, load_json,
                         require, sha)

NATIVE = ("windows-build", "ctest", "shader-manifest", "device-reset",
          "restart", "map-switch", "old-new-settings", "ui-backend-1",
          "ui-backend-2", "first-run-migration", "stale-action", "cli-import",
          "phase-01", "phase-02", "phase-03", "phase-04", "phase-05", "phase-06",
          "all-map-coverage", "visibility-vfx", "prelude-unchanged")
RESOLUTIONS = ([1920,1080], [2560,1440])
BENCH = [(tuple(r), cache, scene) for r in RESOLUTIONS
         for cache in ("warm","cold") for scene in ("fixed","duel")]
STATUSES = {"PASS","FAIL","BLOCKED","NOT_RUN"}

def finite(x):
    return type(x) in (int,float) and math.isfinite(x)

def timing(run, cold):
    require(run["duration_s"] >= 60 and run["capture_overhead"] is False,
            "short or instrumented run")
    require(finite(run["duration_s"]), "invalid duration")
    out = {}
    for key in ("cpu_ms","gpu_ms","frame_ms"):
        a = run[key]
        require(len(a)>=60 and all(finite(v) and v>0 for v in a), "invalid timings")
        out[key] = dict(zip(("p50","p95","p99"),map(float,np.percentile(a,[50,95,99]))))
    require(len(run["cpu_ms"])==len(run["gpu_ms"])==len(run["frame_ms"]),
            "unpaired frame timings")
    require(abs(sum(run["frame_ms"])/1000 - run["duration_s"]) <= 2,
            "frame coverage does not match run duration")
    worst = sorted(run["frame_ms"],reverse=True)[:max(1,math.ceil(len(run["frame_ms"])*.01))]
    out["one_percent_low_fps"] = 1000 / float(np.mean(worst))
    for key in ("peak_vram_bytes","draw_calls","shader_variants"):
        require(type(run[key]) is int and run[key]>0, "invalid resource counters")
        out[key] = run[key]
    if cold:
        require(finite(run["load_ms"]) and run["load_ms"]>0 and run["cache_reset"],
                "cold-load evidence missing")
        out["load_ms"] = run["load_ms"]
    return out

def benchmark(root, item, suite):
    data = load_json(evidence(root,item["evidence"]))
    require(data["evidence_kind"] == "native" and data["resolution"] == item["resolution"]
            and data["cache"] == item["cache"] and data["scene"] == item["scene"],
            "benchmark identity mismatch")
    require(data["condition"]["gpu"] and data["condition"]["driver"]
            and data["condition"]["clock_policy"] and data["condition"]["route_id"],
            "benchmark conditions incomplete")
    summary = {}
    for role in ("baseline","candidate"):
        group = data[role]
        require(group["commit"] == suite["builds"][role]
                and group["asset_version"] == suite["assets"][role]
                and group["settings"] == suite["settings"][role]
                and group["condition"] == data["condition"], "benchmark provenance mismatch")
        require(len(group["runs"])>=3, "three runs per role required")
        summary[role] = [timing(r,item["cache"]=="cold") for r in group["runs"]]
    base, cand = summary["baseline"], summary["candidate"]
    regressions = {k: float(np.median([r[k]["p95"] for r in cand]) /
                            np.median([r[k]["p95"] for r in base])-1)
                   for k in ("cpu_ms","gpu_ms","frame_ms")}
    return dict(runs=summary,p95_regression=regressions,
                status="PASS" if max(regressions.values())<=.05 else "FAIL")

def renderdoc(root, item):
    report = load_json(evidence(root,item["report"]))
    capture = evidence(root,item["capture"])
    require(capture.suffix.lower()==".rdc" and report["captureSha256"]==sha(capture),
            "capture/report mismatch")
    schema_path = evidence(root,item["schema"])
    # Pin the reviewed importer schema by Git blob identity.
    raw = schema_path.read_bytes()
    require(hashlib.sha1(b"blob " + str(len(raw)).encode() + b"\\0" + raw).hexdigest()
            == "18dd3f6fbbc65db13bc33c9e09d7740603059b97", "unreviewed replay schema")
    from jsonschema import validate
    validate(report,load_json(schema_path))
    require(report["schemaVersion"]=="1.0.0" and report["renderdocVersion"]=="1.39"
            and report["api"]=="D3D11" and report["evidence"]=="native_replay"
            and report["originAttestation"]=="aimval", "not AimVal native replay")
    require(report["timingStatus"]=="available" and report["draws"] and report["textures"]
            and all(finite(d["gpuSeconds"]) and d["gpuSeconds"]>=0 for d in report["draws"]),
            "native timings/resources absent")
    require(report["checks"] and all(c["status"]=="pass" for c in report["checks"])
            and item["binding_review"]=="PASS",
            "binding checks or reviewer missing")
    # The upstream schema and operator review remain mandatory; no guessed binding.
    return dict(draws=len(report["draws"]),textures=len(report["textures"]))

def aggregate(path):
    root = path.parent
    suite = load_json(path)
    require(suite["schema_version"]==2 and suite["evidence_kind"] in ("native","synthetic"),
            "unsupported manifest")
    require(all(re.fullmatch("[a-f0-9]{40}",suite["builds"][k])
                for k in ("baseline","candidate")), "exact commit required")
    require(suite["builds"]["baseline"]!=suite["builds"]["candidate"], "same commits")
    require(suite["builds"]["reference"] and suite["reviewer"], "reference/reviewer missing")
    require(all(suite["assets"][k] and suite["settings"][k] for k in
                ("reference","baseline","candidate")), "settings/assets absent")
    rows = {}
    def record(key,item,fn):
        require(key not in rows, "duplicate case")
        result=dict(status="NOT_RUN",evidence_kind=suite["evidence_kind"],
                    evidence_sha256=None, command=None, exit_code=None)
        try:
            if item is None:
                rows[key]=result; return
            result.update(command=item["command"],exit_code=item["exit_code"])
            require(isinstance(item["command"],str) and item["command"].strip()
                    and type(item["exit_code"]) is int,"execution metadata missing")
            result["evidence_sha256"]=item["evidence"]["sha256"]
            evidence(root,item["evidence"])
            result.update(fn())
            if item["exit_code"]!=0:
                result["status"]="FAIL"
        except Exception as exc:
            result.update(status="BLOCKED",reason=type(exc).__name__)
        rows[key]=result
    classes=set()
    for item in suite.get("visual",[]):
        def run_visual(item=item):
            case=load_json(evidence(root,item["evidence"]))
            require(case["scene"]==item["scene"],"scene mismatch")
            rois,kinds=capture_case(root,case,suite)
            classes.update(kinds)
            return dict(status="PASS" if all(r["status"]=="PASS" for r in rois) else "FAIL",
                        rois=rois)
        record("visual:"+item["scene"],item,run_visual)
    for scene in SCENES:
        if "visual:"+scene not in rows: record("visual:"+scene,None,lambda:{})
    rows["roi-class-coverage"]=dict(status="PASS" if CLASSES<=classes else "BLOCKED",
         evidence_kind=suite["evidence_kind"],evidence_sha256=sha(path),command=None,exit_code=None)
    def bench_key(res,cache,scene):
        return "bench:"+str(res[0])+":"+cache+":"+scene
    for item in suite.get("benchmarks",[]):
        key=bench_key(item["resolution"],item["cache"],item["scene"])
        require((tuple(item["resolution"]),item["cache"],item["scene"]) in BENCH,"unknown benchmark")
        record(key,item,lambda:benchmark(root,item,suite))
    for res,cache,scene in BENCH:
        key=bench_key(res,cache,scene)
        if key not in rows: record(key,None,lambda:{})
    for role in ("baseline","candidate"):
        item=suite.get("renderdoc",{}).get(role)
        def inspect(item=item,role=role):
            require(item["commit"]==suite["builds"][role],"replay commit mismatch")
            return dict(status="PASS",**renderdoc(root,item))
        record("renderdoc:"+role,item,inspect)
    for key in NATIVE:
        item=suite.get("native_checks",{}).get(key)
        def attest(item=item):
            require(item["commit"]==suite["builds"]["candidate"]
                    and item["reviewer"]==suite["reviewer"]
                    and item["status"] in STATUSES,"native review provenance missing")
            return dict(status=item["status"])
        record(key,item,attest)
    status = ("FAIL" if any(r["status"]=="FAIL" for r in rows.values()) else
              "BLOCKED" if suite["evidence_kind"]!="native" or
              any(r["status"]!="PASS" for r in rows.values()) else "PASS")
    return dict(schema_version=2,status=status,evidence_kind=suite["evidence_kind"],
                manifest_sha256=sha(path),builds=suite["builds"],
                proposed_thresholds=LIMITS,tests=rows)

def main():
    p=argparse.ArgumentParser()
    p.add_argument("manifest",type=Path)
    p.add_argument("--out",type=Path,required=True)
    args=p.parse_args()
    try:
        report=aggregate(args.manifest)
    except Exception as exc:
        report=dict(schema_version=2,status="BLOCKED",reason=type(exc).__name__)
    with args.out.open("x",encoding="utf-8") as f:
        json.dump(report,f,indent=2,allow_nan=False)
    return {"PASS":0,"FAIL":2,"BLOCKED":3}[report["status"]]

if __name__=="__main__":
    sys.exit(main())
