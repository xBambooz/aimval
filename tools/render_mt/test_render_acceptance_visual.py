import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


class VisualCommandTests(unittest.TestCase):
    def test_cli(self):
        with tempfile.TemporaryDirectory() as root:
            root = Path(root)
            a, b, heat = [root / n for n in ('a.json', 'b.json', 'diff.ppm')]
            metadata = dict.fromkeys(('scene', 'camera_replay_sha256', 'fov', 'animation_seed', 'animation_time', 'asset_sha256', 'settings_sha256'), 'fixture')
            metadata['resolution'] = [1, 1]
            image = dict(width=1, height=1, rgb=[0, 0, 0], metadata=metadata)
            a.write_text(json.dumps(image))
            b.write_text(json.dumps(image))
            cmd = [sys.executable, str(Path(__file__).with_name('render_acceptance_visual.py')), str(a), str(b), '--heatmap', str(heat)]
            def run(*args):
                return subprocess.run(cmd + list(args), capture_output=True, text=True, check=False)
            self.assertEqual(run().returncode, 0)
            image['rgb'] = [0, 1, 0]
            b.write_text(json.dumps(image))
            self.assertEqual(run().returncode, 1)
            self.assertEqual(run('--tolerance', '1').returncode, 2)
            r = run('--tolerance', '1', '--justification', 'synthetic fixture')
            self.assertEqual(r.returncode, 2)
            self.assertEqual(json.loads(r.stdout)['native_acceptance'], 'BLOCKED')
            self.assertTrue(heat.read_bytes().endswith(bytes([1, 0, 0])))
            image['metadata']['scene'] = 'different'
            b.write_text(json.dumps(image))
            self.assertEqual(run().returncode, 2)
