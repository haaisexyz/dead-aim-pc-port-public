"""Regression tests for the rifle benchmark. No game or graphics driver needed."""
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from medir_rajadas import measure, check


class RifleTiming(unittest.TestCase):
    def setUp(self):
        root = tempfile.TemporaryDirectory()
        self.addCleanup(root.cleanup)
        self.logs = Path(root.name)
        shots = [10 + 6*i for i in range(48)] + [410 + 6*i for i in range(47)]
        (self.logs / "rda_jogo.log").write_text("".join(
            f"[rifle] v{i} player=Fongling room=1/13 spent=1 remaining=1\n" for i in shots
        ) + "[teste] fim\n")
        (self.logs / "frames.csv").write_text("frequency,60000\n" +
                                             "".join(f"{i*1000},{i}\n" for i in range(730)))
        self.present()

    def present(self, missed=-1):
        (self.logs / "apresenta.csv").write_text("qpc,resultado\n" +
            "".join(f"{i*1000+10},{1 if i != missed else -1}\n" for i in range(730)))

    def test_two_complete_bursts(self):
        bursts = list(measure(self.logs, "Fongling"))
        check(self.logs, "Fongling", bursts)
        self.assertEqual([b.rounds for b in bursts], [48, 47])
        self.assertAlmostEqual(max(bursts[0].intervals), 1000/60)
        self.assertFalse(list(measure(self.logs, "Bruce")))

    def test_failed_present_counts_even_when_production_is_perfect(self):
        self.present(missed=20)
        bursts = list(measure(self.logs, "Fongling"))
        self.assertAlmostEqual(max(bursts[0].intervals), 2000/60)
        with self.assertRaisesRegex(ValueError, "25 ms"):
            check(self.logs, "Fongling", bursts)

    def test_missing_tail_fails(self):
        (self.logs / "apresenta.csv").write_text("qpc,resultado\n0,1\n1000,1\n")
        with self.assertRaisesRegex(ValueError, "Incomplete"):
            list(measure(self.logs, "Fongling"))


if __name__ == "__main__":
    unittest.main()
