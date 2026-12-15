import unittest
from compare import compare, linear

class MetricsTests(unittest.TestCase):
    def test_identity(self):
        r=compare([(0,0,0),(255,255,255)],[(0,0,0),(255,255,255)])
        self.assertEqual(r["linear_luminance_mae"],0)
        self.assertAlmostEqual(r["global_roi_ssim"],1)
    def test_black_white(self):
        r=compare([(0,0,0)],[(255,255,255)])
        self.assertAlmostEqual(r["linear_luminance_mae"],1)
        self.assertEqual(r["candidate_clipped_fraction"],1)
    def test_gamma(self):
        self.assertAlmostEqual(linear(128),.2158605,places=6)
    def test_empty_or_mismatched(self):
        for a,b in (([],[]), ([(0,0,0)],[])):
            with self.assertRaises(ValueError):
                compare(a,b)
if __name__=="__main__":
    unittest.main()
