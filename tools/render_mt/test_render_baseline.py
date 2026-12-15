import unittest
from render_baseline import analyze, summarize

def fixture(values, dropped=0):
    return {"render_baseline": {"schema_version": 1, "kind": "synthetic", "dropped_records": dropped,
        "frames": [{"frame_id": i+1, "frame_time_ms": v, "invalid_reason": None}
                   for i, v in enumerate(values)]}}

class BaselineTests(unittest.TestCase):
    def test_synthetic_percentiles(self):
        values = [2.] * 99 + [10.]
        s = summarize(values)
        self.assertEqual(s["median_ms"], 2.)
        self.assertEqual(s["p99_ms"], 2.)
        self.assertEqual(s["p99_9_ms"], 10.)
        self.assertEqual(s["one_percent_low_fps"], 100.)
        self.assertAlmostEqual(s["mean_fps"], 1000/2.08)
    def test_empty_invalid(self):
        self.assertIsNone(summarize([]))
        for value in [0, -1, float("nan"), float("inf"), None, True]:
            self.assertIsNone(summarize([value]))
        self.assertFalse(analyze(fixture([]), 0, 1)["complete"])
    def test_window(self):
        r = analyze(fixture([10.] * 100), .1, .5)
        self.assertTrue(r["complete"])
        self.assertEqual(r["kind"], "synthetic")
        self.assertEqual(r["metrics"]["mean_fps"], 100.)
    def test_bad_frame(self):
        r = analyze(fixture([10., None, 10., 10.]), 0, .02)
        self.assertFalse(r["complete"])
        self.assertEqual(r["invalid_reasons"]["invalid_interval"], 1)
    def test_drop_and_duplicate(self):
        with self.assertRaises(ValueError):
            analyze(fixture([10.], 1), 0, .01)
        f = fixture([10., 10.])
        f["render_baseline"]["frames"][1]["frame_id"] = 1
        with self.assertRaises(ValueError):
            analyze(f, 0, .01)

if __name__ == "__main__":
    unittest.main()
