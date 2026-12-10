import importlib.util
from pathlib import Path
import unittest


spec = importlib.util.spec_from_file_location(
    "decor_collision", Path(__file__).with_name("generate-decor-collision.py")
)
decor = importlib.util.module_from_spec(spec)
spec.loader.exec_module(decor)


class CollisionClassificationTest(unittest.TestCase):
    def test_solid_without_simple_collision_ignores_pawn(self):
        self.assertEqual(decor.classify_collision("BlockAll", None, None, "BlockAll", False), "pawn_only")
        self.assertEqual(decor.classify_collision("BlockAll", None, None, "BlockAll", True), "solid")


if __name__ == "__main__":
    unittest.main()
