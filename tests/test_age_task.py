from __future__ import annotations

import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).parents[1]


class ArroganceTaskTests(unittest.TestCase):
    def test_harness(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            executable = Path(temporary) / "age_task_harness"
            subprocess.run(
                [
                    "cc",
                    "-std=c11",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    "-pedantic",
                    f"-I{ROOT / 'include'}",
                    str(ROOT / "tests" / "age_task_harness.c"),
                    str(ROOT / "core" / "age_task.c"),
                    str(ROOT / "core" / "age_trace.c"),
                    str(ROOT / "core" / "age_arm64_pt.c"),
                    str(ROOT / "core" / "age_kernel_task.c"),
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
            self.assertEqual(completed.stdout.strip(), "age task harness: OK")


if __name__ == "__main__":
    unittest.main()
