import json
import tempfile
import unittest
from pathlib import Path
import numpy as np
from visual_gate import metrics, approved, evidence, sha
from phase07_gate import aggregate, timing

class Visual(unittest.TestCase):
    def setUp(self):
        self.a = np.full((16,16,3), 127, dtype=np.uint8)
        self.mask = np.ones((16,16), dtype=bool)
    def test_identity(self):
        m = metrics(self.a,self.a,self.mask)
        self.assertTrue(approved(m))
        self.assertEqual(m["de95"],0)
        self.assertAlmostEqual(m["ssim"],1)
    def test_color_error(self):
        b = self.a.copy()
        b[:,:,0] = 255
        self.assertFalse(approved(metrics(self.a,b,self.mask)))
    def test_mask_excludes_change(self):
        b = self.a.copy()
        b[:4] = 255
        self.mask[:4] = False
        self.assertTrue(approved(metrics(self.a,b,self.mask)))
    def test_no_complete_window(self):
        self.mask[:] = False
        self.mask[::2] = True
        with self.assertRaises(ValueError):
            metrics(self.a,self.a,self.mask)
    def test_evidence_hash(self):
        with tempfile.TemporaryDirectory() as td:
            p = Path(td)/"a"
            p.write_text("fixture")
            item = dict(path="a",sha256=sha(p))
            self.assertEqual(evidence(p.parent,item),p)
            p.write_text("changed")
            with self.assertRaises(ValueError):
                evidence(p.parent,item)

class Gate(unittest.TestCase):
    def test_missing_cases_block(self):
        with tempfile.TemporaryDirectory() as td:
            p = Path(td)/"suite.json"
            roles = ("baseline","candidate","reference")
            suite = dict(schema_version=2,evidence_kind="synthetic",
                         builds=dict(baseline="a"*40,candidate="b"*40,reference="fixture"),
                         reviewer="fixture",assets={r:"fixture" for r in roles},
                         settings={r:{"fixture":True} for r in roles})
            p.write_text(json.dumps(suite))
            report=aggregate(p)
            self.assertEqual(report["status"],"BLOCKED")
            self.assertEqual(report["tests"]["visual:ascent-a-main"]["status"],"NOT_RUN")
            self.assertEqual(report["tests"]["windows-build"]["status"],"NOT_RUN")
    def test_timing_and_capture_overhead(self):
        run=dict(duration_s=60,capture_overhead=False,
                 cpu_ms=[5]*6000,gpu_ms=[6]*6000,frame_ms=[10]*6000,
                 peak_vram_bytes=1,draw_calls=1,shader_variants=1)
        self.assertAlmostEqual(timing(run,False)["one_percent_low_fps"],100)
        run["capture_overhead"]=True
        with self.assertRaises(ValueError):
            timing(run,False)
    def test_cold_requires_load_time(self):
        run=dict(duration_s=60,capture_overhead=False,
                 cpu_ms=[5]*6000,gpu_ms=[6]*6000,frame_ms=[10]*6000,
                 peak_vram_bytes=1,draw_calls=1,shader_variants=1)
        with self.assertRaises((ValueError,KeyError)):
            timing(run,True)

if __name__=="__main__":
    unittest.main()
