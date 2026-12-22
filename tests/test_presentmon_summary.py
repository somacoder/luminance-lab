import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))

import summarize_presentmon


class PresentMonSummaryTests(unittest.TestCase):
    def test_reads_v1_and_v2_metric_headers(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            wait = root / "capture-01-wait.presentmon.csv"
            wait.write_text(
                "Application,FrameTime,CPUBusy,CPUWait,GPUTime,GPUBusy,DisplayLatency\n"
                "LuminanceLab.exe,0.10,0.06,0.04,0.03,0.02,NA\n"
                "LuminanceLab.exe,0.20,0.12,0.08,0.05,0.03,NA\n",
                encoding="utf-8",
            )
            ring = root / "capture-01-ring.presentmon.csv"
            ring.write_text(
                "Application,MsBetweenPresents,MsInPresentAPI,MsCPUBusy,MsCPUWait,"
                "MsGPUTime,MsGPUBusy,DisplayLatency\n"
                "LuminanceLab.exe,0.08,0.02,0.04,0.02,0.03,0.02,NA\n"
                "LuminanceLab.exe,0.12,0.03,0.06,0.03,0.04,0.03,NA\n",
                encoding="utf-8",
            )

            samples = summarize_presentmon.read_captures([wait, ring])

            self.assertEqual(samples["wait"]["frame_interval"], [0.10, 0.20])
            self.assertEqual(samples["wait"]["gpu_time"], [0.03, 0.05])
            self.assertEqual(samples["ring"]["frame_interval"], [0.08, 0.12])
            self.assertEqual(samples["ring"]["present_api"], [0.02, 0.03])
            self.assertNotIn("display_latency", samples["wait"])

    def test_fails_when_capture_has_no_app_frames(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            captures = []
            for mode in ("wait", "ring"):
                capture = root / f"capture-{mode}.presentmon.csv"
                capture.write_text(
                    "Application,FrameTime,GPUTime\n"
                    "other.exe,0.10,0.02\n",
                    encoding="utf-8",
                )
                captures.append(capture)

            with self.assertRaisesRegex(ValueError, "need successful PresentMon captures"):
                summarize_presentmon.read_captures(captures)


if __name__ == "__main__":
    unittest.main()
