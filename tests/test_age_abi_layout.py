from __future__ import annotations

import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).parents[1]


class ArroganceAbiLayoutTests(unittest.TestCase):
    def test_layout(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            executable = Path(temporary) / "age_abi_layout_harness"
            subprocess.run(
                [
                    "cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                    "-pedantic", f"-I{ROOT / 'include'}",
                    str(ROOT / "tests" / "age_abi_layout_harness.c"),
                    "-o", str(executable),
                ],
                check=True,
                cwd=ROOT,
            )
            completed = subprocess.run(
                [str(executable)], check=True, cwd=ROOT,
                capture_output=True, text=True)
            self.assertEqual(completed.stdout.strip(),
                             "age ABI layout harness: OK")


if __name__ == "__main__":
    unittest.main()
