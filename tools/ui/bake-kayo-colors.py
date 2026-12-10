"""Bakes one KAY/O portrait per lobby color for the Duel lobby color picker.

Usage: python tools/ui/bake-kayo-colors.py <aimval.exe> <assets-local> [--eye X Y Z] [--yaw DEG] [--pitch DEG] [--fov-crop PX]

Each portrait is an offscreen `aimval.exe --shot ... --agent-shot` render of the default agent with
team_tint set to the color index (the same tint path the game uses for the model color), cropped
square around the upper body and saved as <assets-local>/ui/kayo_colors/kayo_<index>.png (96 px).
Nothing is drawn per frame: the lobby only loads these 8 small files.
"""
import argparse
import json
import os
import subprocess
import tempfile

from PIL import Image

parser = argparse.ArgumentParser()
parser.add_argument("exe")
parser.add_argument("assets")
parser.add_argument("--eye", nargs=3, type=float, default=[-29.0, 5.85, -44.7])
parser.add_argument("--yaw", type=float, default=90.0)
parser.add_argument("--pitch", type=float, default=0.0)
parser.add_argument("--position", nargs=3, type=float, default=[-31.0, 4.0, -44.7])
parser.add_argument("--agent-yaw", type=float, default=0.0)
parser.add_argument("--crop", type=int, default=340)
parser.add_argument("--size", type=int, default=96)
args = parser.parse_args()

out_dir = os.path.join(args.assets, "ui", "kayo_colors")
os.makedirs(out_dir, exist_ok=True)
with tempfile.TemporaryDirectory() as tmp:
    for index in range(8):
        spec = os.path.join(tmp, f"kayo-{index}.json")
        shot = os.path.join(tmp, f"kayo-{index}.png")
        with open(spec, "w", encoding="utf-8") as handle:
            json.dump({"position": args.position, "yaw": args.agent_yaw, "look": "kayo", "motion": "stand",
                       "weapon": "", "seconds": 0, "outline": False, "team_tint": index}, handle)
        command = [args.exe, "--shot", "ascent", "0", "--agent-shot", spec,
                   "--eye", *map(str, args.eye), "--yaw", str(args.yaw), "--pitch", str(args.pitch),
                   "--shot-size", "960x720", "--out", shot]
        subprocess.run(command, cwd=os.path.dirname(args.exe), timeout=180, check=False)
        image = Image.open(shot).convert("RGBA")
        width, height = image.size
        half = args.crop // 2
        box = (width // 2 - half, height // 2 - half, width // 2 + half, height // 2 + half)
        image.crop(box).resize((args.size, args.size), Image.LANCZOS).save(os.path.join(out_dir, f"kayo_{index}.png"))
        print("baked", index)
