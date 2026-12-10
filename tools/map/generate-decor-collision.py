import argparse
import glob
import json
import math
import os
import struct
from collections import defaultdict

MAPS = {
    "infinity": "Infinity",
    "ascent": "Ascent",
    "duality": "Duality",
    "rook": "Rook",
    "triad": "Triad",
    "port": "Port",
    "jam": "Jam",
    "pitt": "Pitt",
    "juliett": "Juliett",
    "bonsai": "Bonsai",
    "plummet": "Plummet",
}

NO_COLLISION_PROFILES = {
    "NoCollision",
    "OverlapAll",
    "OverlapAllDynamic",
    "UI",
    "Trigger",
    "NoCollision_QueryOnly",
}


def load_static_meshes(sm_dir):
    sm_info = {}
    for path in glob.glob(os.path.join(sm_dir, "**", "*.json"), recursive=True):
        name = os.path.splitext(os.path.basename(path))[0]
        try:
            with open(path, "r", encoding="utf-8") as f:
                data = json.load(f)
        except Exception:
            continue
        bs = None
        for exp in data:
            if exp.get("Type") == "BodySetup":
                bs = exp.get("Properties") or {}
                break
        if bs is None:
            sm_info[name] = ("NoBodySetup", None, True)
        else:
            di = bs.get("DefaultInstance") or {}
            # A mesh blocks a pawn capsule sweep only through simple collision: baked
            # AggGeom shapes, or complex-as-simple. A BlockAll profile on a mesh with
            # neither (default trace flag, no shapes) blocks complex traces only.
            simple = bool(bs.get("AggGeom")) or \
                bs.get("CollisionTraceFlag") == "ECollisionTraceFlag::CTF_UseComplexAsSimple"
            sm_info[name] = (di.get("CollisionProfileName"), di.get("CollisionEnabled"), simple)
    return sm_info


def classify_collision(cp, ce, resp, sm_cp, simple=True):
    if ce == "ECollisionEnabled::NoCollision":
        return "none"
    if cp in NO_COLLISION_PROFILES:
        return "none"
    if cp == "IgnoreOnlyPawn":
        return "pawn_only"
    if isinstance(resp, dict):
        rtc = resp.get("ResponseToChannels") or {}
        if rtc.get("Pawn") in ("ECR_Ignore", "ECR_Overlap"):
            return "pawn_only"
    if sm_cp == "NoBodySetup" and cp in (None, "None") and ce in (None, "None"):
        return "none"
    if not simple:
        return "pawn_only"
    return "solid"


def find_map_file(name):
    for d in (".upstream/open-aim/app/site/aim-maps", ".upstream/open-aim/base/aim-maps"):
        p = os.path.join(d, name)
        if os.path.exists(p):
            return p
    return None


def glb_nodes_by_base(glb_path, nc_set):
    with open(glb_path, "rb") as f:
        raw = f.read()
    length = struct.unpack_from("<I", raw, 12)[0]
    doc = json.loads(raw[20 : 20 + length])
    nodes = doc.get("nodes", [])
    by_base = defaultdict(list)
    for node in nodes:
        name = node.get("name", "")
        if "#" not in name or name.startswith("VLayer_"):
            continue
        prefix = name.split("#")[0]
        if prefix in nc_set:
            continue
        base = prefix.split("__c")[0]
        pos = None
        if "matrix" in node and len(node["matrix"]) == 16:
            m = node["matrix"]
            pos = (m[12], m[13], m[14])
        elif "translation" in node and len(node["translation"]) == 3:
            t = node["translation"]
            pos = (t[0], t[1], t[2])
        by_base[base].append((prefix, pos))
    return by_base


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--umaps", default="build/tmp/map-collision-inspect")
    parser.add_argument("--meshes", default="build/tmp/sm-inspect")
    parser.add_argument("--out", default="data/map_decor_collision.json")
    args = parser.parse_args()

    sm_info = load_static_meshes(args.meshes)
    result = {}

    for map_id, umap_prefix in sorted(MAPS.items()):
        files = glob.glob(os.path.join(args.umaps, "**", f"{umap_prefix}_Art*.json"), recursive=True)
        mesh_states = defaultdict(set)
        mixed_instances = defaultdict(list)

        for path in files:
            with open(path, "r", encoding="utf-8") as f:
                data = json.load(f)
            for exp in data:
                if "StaticMeshComponent" not in exp.get("Type", ""):
                    continue
                props = exp.get("Properties") or {}
                sm = props.get("StaticMesh")
                if not isinstance(sm, dict):
                    continue
                obj = sm.get("ObjectName", "")
                if "'" in obj:
                    obj = obj.split("'")[1]
                bi = props.get("BodyInstance") or {}
                ce = bi.get("CollisionEnabled")
                cp = bi.get("CollisionProfileName")
                resp = bi.get("CollisionResponses")
                sm_cp, sm_ce, simple = sm_info.get(obj, (None, None, True))
                eff_cp = cp if cp not in (None, "None") else sm_cp
                eff_ce = ce if ce not in (None, "None") else sm_ce
                state = classify_collision(eff_cp, eff_ce, resp, sm_cp, simple)
                mesh_states[obj].add(state)
                loc = props.get("RelativeLocation")
                if isinstance(loc, dict) and state != "solid":
                    pos = (loc.get("Y", 0.0) / 100.0, loc.get("Z", 0.0) / 100.0, -loc.get("X", 0.0) / 100.0)
                    mixed_instances[obj].append((pos, state))

        glb_path = find_map_file(f"{map_id}.glb")
        col_path = find_map_file(f"{map_id}.collision.json")
        with open(col_path, "r", encoding="utf-8") as f:
            nc = set(json.load(f).get("noCollision", []))
        by_base = glb_nodes_by_base(glb_path, nc)

        no_coll_bases = []
        ignore_pawn_bases = []
        no_coll_nodes = []
        ignore_pawn_nodes = []
        no_coll_ism = []
        ignore_pawn_ism = []

        for base in sorted(by_base.keys()):
            states = mesh_states.get(base)
            if not states:
                # Instanced static mesh actors export no StaticMesh or BodyInstance, so the
                # mesh asset's own BodySetup (found by the actor's base name) is the only fact.
                info = sm_info.get(base)
                if info is None:
                    continue
                states = {classify_collision(info[0], info[1], None, info[0], info[2])}
            if states == {"none"}:
                no_coll_bases.append(base)
            elif "solid" not in states:
                ignore_pawn_bases.append(base)
            elif len(states) > 1:
                for pos, st in mixed_instances.get(base, []):
                    best = None
                    best_d2 = 0.05 * 0.05
                    for prefix, npos in by_base[base]:
                        if npos is None:
                            continue
                        dx = npos[0] - pos[0]
                        dy = npos[1] - pos[1]
                        dz = npos[2] - pos[2]
                        d2 = dx * dx + dy * dy + dz * dz
                        if d2 < best_d2:
                            best_d2 = d2
                            best = prefix
                    if best is not None:
                        if st == "none":
                            no_coll_nodes.append(best)
                        else:
                            ignore_pawn_nodes.append(best)

        # Instanced mesh instances (GLB nodes named "<mesh>#<id>", no "__c") export no component
        # data, so they take the mesh asset's own BodySetup, whatever the base's other instances use.
        done = set(no_coll_bases) | set(ignore_pawn_bases)
        for base, nodes in by_base.items():
            info = sm_info.get(base)
            if info is None or base in done or not any("__c" not in prefix for prefix, _ in nodes):
                continue
            state = classify_collision(info[0], info[1], None, info[0], info[2])
            if state == "none":
                no_coll_ism.append(base)
            elif state == "pawn_only":
                ignore_pawn_ism.append(base)

        result[map_id] = {
            "noCollisionBases": sorted(set(no_coll_bases)),
            "ignorePawnBases": sorted(set(ignore_pawn_bases)),
            "noCollisionNodes": sorted(set(no_coll_nodes)),
            "ignorePawnNodes": sorted(set(ignore_pawn_nodes)),
            "noCollisionIsm": sorted(set(no_coll_ism)),
            "ignorePawnIsm": sorted(set(ignore_pawn_ism)),
        }
        print(
            f"{map_id:10s}: noCollBases={len(no_coll_bases):3d} ignorePawnBases={len(ignore_pawn_bases):3d} "
            f"noCollNodes={len(result[map_id]['noCollisionNodes']):3d} ignorePawnNodes={len(result[map_id]['ignorePawnNodes']):3d}"
        )

    os.makedirs(os.path.dirname(args.out), exist_ok=True)
    with open(args.out, "w", encoding="utf-8") as f:
        json.dump(result, f, indent=2)
        f.write("\n")
    print("Wrote", args.out, "size=", os.path.getsize(args.out))


if __name__ == "__main__":
    main()
