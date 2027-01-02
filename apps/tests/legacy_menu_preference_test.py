"""Capture Video settings using a profile that previously selected ImGui."""

import os
from pathlib import Path
import subprocess
import sys
import tempfile


client = Path(sys.argv[1]).resolve()
capture = Path(sys.argv[2]).resolve()
with tempfile.TemporaryDirectory() as directory:
    profile = Path(directory)
    settings = profile / "settings.json"
    settings.write_text('{"cap":144}', encoding="utf-8")
    settings.with_suffix(".imgui-ui").touch()
    (profile / "account.json").write_text('{"firstLaunchSeen":true}', encoding="utf-8")
    env = dict(os.environ, AIMVAL_PLAYER_SETTINGS=str(settings), AIMVAL_TEST_MENU_SETTLE="1",
               APPDATA=directory, LOCALAPPDATA=directory)
    env.pop("AIMVAL_RML_UI", None)
    subprocess.run(
        [str(client), "--menu-screen", "video", "--menu-size", "1920x1080", "--out", str(capture)],
        cwd=client.parent, env=env, check=True, timeout=60,
    )
    assert settings.read_text(encoding="utf-8") == '{"cap":144}'
assert capture.stat().st_size > 0
print(f"RmlUi Video settings opened with the legacy marker present: {capture}")
