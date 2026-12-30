from __future__ import annotations

import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).parents[1]


class ArroganceCoreTests(unittest.TestCase):
    def test_host_simulator(self) -> None:
        sources = [
            ROOT / "core" / "age_core.c",
            ROOT / "core" / "age_service.c",
            ROOT / "core" / "age_async.c",
            ROOT / "core" / "age_scheduler.c",
            ROOT / "core" / "age_process.c",
            ROOT / "core" / "age_patch.c",
            ROOT / "core" / "age_fault.c",
            ROOT / "core" / "age_xox_auth.c",
            ROOT / "core" / "age_xox_loader.c",
            ROOT / "xox" / "age_xox_image.c",
            ROOT / "xox" / "age_xox_link.c",
            ROOT / "tests" / "age_core_harness.c",
        ]
        with tempfile.TemporaryDirectory() as temporary:
            executable = Path(temporary) / "age_core_harness"
            compile_command = [
                "cc",
                "-std=c11",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-pedantic",
                f"-I{ROOT / 'include'}",
                f"-I{ROOT / 'core'}",
                *(str(source) for source in sources),
                "-o",
                str(executable),
            ]
            subprocess.run(compile_command, check=True, cwd=ROOT)
            completed = subprocess.run(
                [str(executable)],
                check=True,
                cwd=ROOT,
                capture_output=True,
                text=True,
            )
            self.assertEqual(completed.stdout.strip(), "age core harness: OK")


if __name__ == "__main__":
    unittest.main()
