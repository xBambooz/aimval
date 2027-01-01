"""Run against a staged client with the normal AimVal asset environment."""

import csv
import json
import os
from pathlib import Path
import subprocess
import sys


client = Path(sys.argv[1]).resolve()
evidence = Path(sys.argv[2]).resolve()
profile = evidence / "profile"
positions = profile / "practice-positions" / "ascent"
positions.mkdir(parents=True, exist_ok=True)
(profile / "account.json").write_text('{"firstLaunchSeen":true}', encoding="utf-8")

feet = [-31, 4.00000033841821, -44.7]
yaw, pitch = 1.45, -0.3
(positions / "fixture.json").write_text(
    json.dumps(dict(feet=feet, yaw=yaw, pitch=pitch, incendiary=True)),
    encoding="utf-8",
)
trace = evidence / "camera.csv"
frames = evidence / "frames"
image = frames / "frame_00000.png"
for output in (trace, image):
    output.unlink(missing_ok=True)

env = dict(
    os.environ,
    APPDATA=str(profile),
    AIMVAL_PLAYER_SETTINGS=str(profile / "settings.json"),
    AIMVAL_TEST_MENU_CONTROL="[action=practice-map][value=ascent]|[action=practice-position]",
    AIMVAL_FRAME_DUMP=str(frames),
    AIMVAL_CAMERA_TRACE=str(trace),
)
subprocess.run(
    [str(client), "--menu-screen", "practice", "--menu-size", "1280x720",
     "--frames", "8", "--out", str(evidence / "menu.png")],
    cwd=client.parent, env=env, check=True, timeout=60,
)
with trace.open(newline="", encoding="utf-8") as file:
    camera = next(csv.DictReader(file), None)
assert camera is not None, "The saved lineup did not enter gameplay"
for field, expected in zip(("x", "z", "yaw", "pitch"), (feet[0], feet[2], yaw, pitch)):
    assert abs(float(camera[field]) - expected) < 0.001, (field, camera[field], expected)
assert image.is_file(), "The saved Incendiary trajectory did not render"
print(f"Saved Ascent lineup reopened at the recorded position and view: {image}")
