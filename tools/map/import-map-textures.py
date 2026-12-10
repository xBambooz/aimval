"""Extract source-size map textures for the AimVal map packs.

The openVaim map GLBs carry downsampled base color textures and no normals. This tool reads the
map GLB material names, finds the matching VALORANT material instances in the game paks, exports
their Diffuse/Normal textures at the authored resolution, encodes them to KTX2, and writes a
manifest that aimval_import applies while building maps/<id>.pack.

Output (git ignored): assets-local/aim-maps-hires/<map>.textures.json and <map>/*.ktx2.

Usage:
  python tools/map/import-map-textures.py --maps ascent rook
  python tools/map/import-map-textures.py --all
"""

import argparse
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

MAP_FOLDERS = {
    "ascent": "Ascent",
    "bonsai": "Bonsai",
    "canyon": "Canyon",
    "duality": "Duality",
    "infinity": "Infinity",
    "jam": "Jam",
    "juliett": "Juliett",
    "pitt": "Pitt",
    "plummet": "Plummet",
    "port": "Port",
    "rook": "Rook",
    "triad": "Triad",
}

# Names the bake appends to a material instance for vertex color, minimum light or actor variants.
VARIANT_SUFFIXES = (
    "_Inst", "_M", "_A", "_B", "_0", "_1", "_2", "_3", "_4",
)
FLAT_NORMALS = ("flatnormal",)


def repo_root():
    return Path(__file__).resolve().parents[2]


def game_running():
    out = subprocess.run(
        ["tasklist", "/FI", "IMAGENAME eq VALORANT-Win64-Shipping.exe", "/NH"],
        capture_output=True, text=True, check=False,
    ).stdout
    return "VALORANT-Win64-Shipping" in out


def find_glb(root, map_id):
    for base in (root / ".upstream" / "open-aim" / "app" / "site" / "aim-maps",
                 root / ".upstream" / "open-aim" / "base" / "aim-maps"):
        path = base / (map_id + ".glb")
        if path.is_file():
            return path
    raise SystemExit(f"missing map GLB for {map_id}; run tools/upstream/sync.mjs")


def glb_materials(path):
    data = path.read_bytes()
    if struct.unpack_from("<I", data, 0)[0] != 0x46546C67:
        raise SystemExit(f"{path}: not a GLB")
    json_len = struct.unpack_from("<I", data, 12)[0]
    gltf = json.loads(data[20:20 + json_len].decode("utf-8"))
    textures = gltf.get("textures") or []
    images = gltf.get("images") or []
    views = gltf.get("bufferViews") or []
    payload = 20 + json_len + 8
    result = {}
    for material in gltf.get("materials") or []:
        base = (material.get("pbrMetallicRoughness") or {}).get("baseColorTexture")
        if not base:
            continue
        texture = textures[base["index"]]
        image_index = texture.get("source")
        if image_index is None:
            image_index = (texture.get("extensions") or {}).get(
                "KHR_texture_basisu", {}).get("source")
        if image_index is None:
            continue
        image = images[image_index]
        view = views[image["bufferView"]]
        start = payload + view.get("byteOffset", 0)
        dims = None
        if image.get("mimeType") == "image/ktx2":
            dims = (struct.unpack_from("<I", data, start + 20)[0],
                    struct.unpack_from("<I", data, start + 24)[0])
        elif image.get("mimeType") == "image/png":
            dims = (struct.unpack_from(">I", data, start + 16)[0],
                    struct.unpack_from(">I", data, start + 20)[0])
        result[material["name"]] = {"base": dims}
    return result


def run(command, **kwargs):
    result = subprocess.run(command, capture_output=True, text=True, check=False, **kwargs)
    if result.returncode != 0:
        raise SystemExit(f"{' '.join(map(str, command))}\n{result.stdout}\n{result.stderr}")
    return result.stdout


def package_names(extractor, cache):
    listing = cache / "mi-packages.txt"
    if listing.is_file():
        return [line.strip() for line in listing.read_text(encoding="utf-8").splitlines()
                if line.strip().endswith(".uasset")]
    cache.mkdir(parents=True, exist_ok=True)
    output = run([extractor, "list", r".*_MI\.uasset$"])
    lines = [line.strip() for line in output.splitlines()
             if line.strip().endswith(".uasset") and line.strip().startswith("ShooterGame/")]
    listing.write_text("\n".join(lines) + "\n", encoding="utf-8")
    return lines


def material_candidates(name):
    stripped = re.sub(r"__vc[0-9a-f]+$", "", name)
    stripped = re.sub(r"__minlight$", "", stripped)
    candidates = [name, stripped]
    for suffix in VARIANT_SUFFIXES:
        if stripped.endswith(suffix) and len(stripped) > len(suffix):
            candidates.append(stripped[:-len(suffix)])
    if re.search(r"_MI\d$", stripped):
        candidates.append(stripped[:-1])
    return candidates


def resolve_packages(names, packages, folder):
    by_name = {}
    for path in packages:
        base = path.rsplit("/", 1)[-1][:-len(".uasset")]
        by_name.setdefault(base, []).append(path)
    preferred = f"/Environment/{folder}/"
    chosen = {}
    for name in names:
        for candidate in material_candidates(name):
            matches = by_name.get(candidate)
            if not matches:
                continue
            matches = sorted(matches)
            local = [path for path in matches if preferred in path]
            chosen[name] = (local[0] if local else matches[0])[:-len(".uasset")]
            break
    return chosen


def export_json(extractor, package_paths, out_dir, force):
    out_dir.mkdir(parents=True, exist_ok=True)
    targets = [out_dir / (path + ".json") for path in package_paths]
    if not force and all(path.is_file() for path in targets):
        return
    pattern_file = out_dir.parent / "material-regex.txt"
    pattern = "|".join("^" + re.escape(path) + r"\.uasset$" for path in package_paths)
    pattern_file.write_text(pattern, encoding="utf-8")
    run([extractor, "json", "@" + pattern_file.resolve().as_posix(), out_dir.resolve().as_posix()])


def parse_material(path):
    data = json.loads(path.read_text(encoding="utf-8", errors="replace"))
    if isinstance(data, list):
        data = next((entry for entry in data if isinstance(entry, dict) and entry.get("Type")
                     in ("MaterialInstanceConstant", "Material")), None)
    if not isinstance(data, dict):
        return None
    textures = {}
    for entry in (data.get("Properties") or {}).get("TextureParameterValues") or []:
        parameter = ((entry.get("ParameterInfo") or {}).get("Name") or "").lower()
        value = (entry.get("ParameterValue") or {}).get("ObjectPath") or ""
        if not value:
            continue
        if "diffuse" in parameter or "base color" in parameter:
            textures.setdefault("diffuse", value)
        elif "normal" in parameter:
            textures.setdefault("normal", value)
    return {"package": data.get("Package", ""), "textures": textures}


def texture_package(object_path):
    package = object_path.rsplit(".", 1)[0]
    if package.startswith("/Game/"):
        return "ShooterGame/Content/" + package[len("/Game/"):]
    return None


def png_dimensions(path):
    data = path.read_bytes()
    return struct.unpack_from(">I", data, 16)[0], struct.unpack_from(">I", data, 20)[0]


def export_textures(extractor, texture_paths, out_dir, force):
    out_dir.mkdir(parents=True, exist_ok=True)
    targets = [out_dir / (path + ".png") for path in texture_paths]
    if not force and all(path.is_file() for path in targets):
        return
    pattern_file = out_dir.parent / "texture-regex.txt"
    pattern = "|".join("^" + re.escape(path) + r"\.uasset$" for path in texture_paths)
    pattern_file.write_text(pattern, encoding="utf-8")
    run([extractor, "export", "@" + pattern_file.resolve().as_posix(),
         out_dir.resolve().as_posix(), "gltf"])


def flip_green(source, target):
    from PIL import Image
    import numpy as np
    image = Image.open(source).convert("RGBA")
    array = np.array(image)
    array[:, :, 1] = 255 - array[:, :, 1]
    Image.fromarray(array, "RGBA").save(target)


def encode(basisu, png, ktx2, normal, force):
    if not force and ktx2.is_file() and ktx2.stat().st_mtime >= png.stat().st_mtime:
        return
    source = png
    temporary = None
    if normal:
        temporary = ktx2.with_suffix(".flip.png")
        flip_green(png, temporary)
        source = temporary
    try:
        run([basisu, "-ktx2", "-uastc", "-uastc_level", "2", "-mipmap",
             "-output_file", ktx2.as_posix(), source.as_posix()])
    finally:
        if temporary and temporary.is_file():
            temporary.unlink()


def process_map(root, map_id, options):
    folder = MAP_FOLDERS[map_id]
    glb = find_glb(root, map_id)
    materials = glb_materials(glb)
    packages = package_names(options.extractor, options.cache)
    chosen = resolve_packages(materials.keys(), packages, folder)
    cache = options.cache / map_id
    export_json(options.extractor, sorted(set(chosen.values())), cache / "json", options.force)

    source = {}
    for name, package in chosen.items():
        path = cache / "json" / (package + ".json")
        if not path.is_file():
            continue
        parsed = parse_material(path)
        if not parsed:
            continue
        source[name] = parsed

    wanted = {"diffuse": {}, "normal": {}}
    for name, parsed in source.items():
        for kind, object_path in parsed["textures"].items():
            package = texture_package(object_path)
            if not package:
                continue
            wanted[kind].setdefault(package, set()).add(name)
    texture_paths = sorted(set(wanted["diffuse"]) | set(wanted["normal"]))
    png_root = cache / "png"
    export_textures(options.extractor, texture_paths, png_root, options.force)

    png_by_package = {}
    for package in texture_paths:
        path = png_root / (package + ".png")
        if path.is_file():
            png_by_package[package] = path

    # A material name can appear in several map folders; the chosen package owns its texture.
    # Output names are stable per source texture; disambiguate basename collisions.
    output_names = {}
    used = {}
    for package in sorted(png_by_package):
        stem = package.rsplit("/", 1)[-1]
        name = stem
        if name in used and used[name] != package:
            digest = hashlib.sha1(package.encode("utf-8")).hexdigest()[:8]
            name = stem + "__" + digest
        used.setdefault(name, package)
        output_names[package] = name

    out_dir = options.out / map_id
    out_dir.mkdir(parents=True, exist_ok=True)
    encoded = {}
    for package, path in sorted(png_by_package.items()):
        kind = "normal" if package in wanted["normal"] else "diffuse"
        width, height = png_dimensions(path)
        if kind == "normal" and (width <= 16 or height <= 16):
            continue
        if kind == "normal" and any(flat in package.lower() for flat in FLAT_NORMALS):
            continue
        target = out_dir / (output_names[package] + ".ktx2")
        encoded[package] = target
        options.pending.append((path, target, kind == "normal"))

    manifest = {"map": map_id, "materials": {}}
    png_dims = {package: png_dimensions(path) for package, path in png_by_package.items()}
    for name, dims in sorted(materials.items()):
        parsed = source.get(name)
        if not parsed:
            continue
        entry = {}
        diffuse = parsed["textures"].get("diffuse")
        normal = parsed["textures"].get("normal")
        if diffuse:
            texture = texture_package(diffuse)
            if texture in encoded:
                width, height = png_dims[texture]
                base = dims.get("base")
                if not base or width > base[0] or height > base[1]:
                    entry["baseColor"] = relative_asset(encoded[texture], options.out)
        if normal:
            texture = texture_package(normal)
            if texture in encoded:
                entry["normal"] = relative_asset(encoded[texture], options.out)
        if entry:
            manifest["materials"][name] = entry

    options.manifests[map_id] = manifest
    return {
        "map": map_id,
        "glbMaterials": len(materials),
        "mapped": len(source),
        "manifestMaterials": len(manifest["materials"]),
        "diffuse": sum(1 for entry in manifest["materials"].values() if "baseColor" in entry),
        "normal": sum(1 for entry in manifest["materials"].values() if "normal" in entry),
    }


def relative_asset(path, out_root):
    return "aim-maps-hires/" + path.relative_to(out_root).as_posix()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--maps", nargs="+", default=["ascent", "rook"])
    parser.add_argument("--all", action="store_true")
    parser.add_argument("--repo", type=Path, default=repo_root())
    parser.add_argument("--out", type=Path)
    parser.add_argument("--cache", type=Path)
    parser.add_argument("--extractor", type=Path)
    parser.add_argument("--basisu", type=Path)
    parser.add_argument("--jobs", type=int, default=max(2, (os.cpu_count() or 4) // 2))
    parser.add_argument("--force", action="store_true", help="redo exports and encodes")
    parser.add_argument("--dry-run", action="store_true")
    options = parser.parse_args()

    if game_running():
        raise SystemExit("VALORANT is running; close it before extracting textures")
    if options.all:
        options.maps = sorted(MAP_FOLDERS)
    options.out = options.out or options.repo / "assets-local" / "aim-maps-hires"
    options.cache = options.cache or options.repo / "build" / "tmp" / "map-textures"
    options.extractor = options.extractor or (
        options.repo / "build" / "tmp" / "skin-extract" / "bin" / "Release" / "net10.0" / "Extract.exe")
    options.basisu = options.basisu or (
        options.repo / ".tools" / "vcpkg" / "packages" / "basisu_x64-windows" / "tools" / "basisu"
        / "basisu.exe")
    if not options.extractor.is_file():
        raise SystemExit(f"missing extractor: {options.extractor}; build tools/skins/extract")
    if not options.basisu.is_file():
        raise SystemExit(f"missing basisu: {options.basisu}")

    options.pending = []
    options.manifests = {}
    reports = []
    for map_id in options.maps:
        report = process_map(options.repo, map_id, options)
        reports.append(report)

    if options.dry_run:
        for report in reports:
            print(json.dumps(report))
        return

    for map_id, manifest in options.manifests.items():
        target = options.out / (map_id + ".textures.json")
        target.write_text(json.dumps(manifest, indent=1) + "\n", encoding="utf-8")

    referenced = set()
    for manifest in options.manifests.values():
        for entry in manifest["materials"].values():
            referenced.update(entry.values())
    options.pending = [item for item in options.pending
                       if "aim-maps-hires/" + item[1].relative_to(options.out).as_posix()
                       in referenced]
    for path in options.out.rglob("*.ktx2"):
        relative = "aim-maps-hires/" + path.relative_to(options.out).as_posix()
        if relative not in referenced:
            path.unlink()

    def work(item):
        png, target, normal = item
        encode(options.basisu, png, target, normal, options.force)
        return target.stat().st_size if target.is_file() else 0

    total = 0
    with ThreadPoolExecutor(max_workers=options.jobs) as pool:
        for size in pool.map(work, options.pending):
            total += size
    for report in reports:
        print(json.dumps(report))
    print(f"encoded {len(options.pending)} textures, {total / 1048576:.1f} MB KTX2")


if __name__ == "__main__":
    main()
