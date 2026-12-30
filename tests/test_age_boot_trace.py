from __future__ import annotations

import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).parents[1]


class ArroganceBootTraceHarnessTests(unittest.TestCase):
    def test_boot_trace_harness(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            executable = Path(temporary) / "age_boot_trace_harness"
            subprocess.run(
                [
                    "cc",
                    "-std=c11",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    "-pedantic",
                    f"-I{ROOT / 'include'}",
                    str(ROOT / "tests" / "age_boot_trace_harness.c"),
                    "-o",
                    str(executable),
                ],
                check=True,
                cwd=ROOT,
            )
            completed = subprocess.run(
                [str(executable)],
                check=True,
                cwd=ROOT,
                capture_output=True,
                text=True,
            )
            self.assertEqual(
                completed.stdout.strip(), "age boot trace harness: OK"
            )


if __name__ == "__main__":
    unittest.main()
