from __future__ import annotations

import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).parents[1]


class ArroganceRustAllocatorTests(unittest.TestCase):
    def test_harness(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            executable = Path(temporary) / "age_memory_allocator_harness"
            subprocess.run(
                [
                    "cargo",
                    "build",
                    "--manifest-path",
                    str(ROOT / "rust" / "memory" / "Cargo.toml"),
                    "--release",
                ],
                check=True,
                cwd=ROOT,
            )
            subprocess.run(
                [
                    "cc",
                    "-std=c11",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    "-pedantic",
                    f"-I{ROOT / 'include'}",
                    str(ROOT / "tests" / "age_memory_allocator_harness.c"),
                    str(ROOT / "rust" / "memory" / "target" / "release" /
                        "libage_memory.a"),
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
            self.assertEqual(completed.stdout.strip(), "age Rust allocator harness: OK")


if __name__ == "__main__":
    unittest.main()
