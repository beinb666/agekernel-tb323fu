from __future__ import annotations

import json
import shutil
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).parents[1]
CONVERTER = ROOT / "scripts" / "elf2xox.py"
XOX_TOOL = ROOT / "scripts" / "xox4_tool.py"
HEADER = struct.Struct("<6IQ11Q2IQ2I2Q2I")


class ElfToXoxTests(unittest.TestCase):
    @unittest.skipUnless(shutil.which("clang"), "clang is required")
    def test_converts_aarch64_relocatable_elf(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            source = directory / "module.c"
            elf = directory / "module.o"
            manifest = directory / "manifest.json"
            image = directory / "module.xox"
            source.write_text(
                """
#include "age/xox_format.h"
static unsigned long state;
static const unsigned long increment = 7;
__attribute__((noinline)) static unsigned long update(void) {
    state += increment;
    return state;
}
__attribute__((section(".text.entry")))
age_status_t age_xox_entry(const struct age_xox_runtime *runtime,
                               age_module_id_t module_id,
                               uint32_t event, const void *payload,
                               size_t payload_size) {
    (void)runtime; (void)module_id; (void)event;
    (void)payload; (void)payload_size;
    return update() ? AGE_OK : AGE_ESTATE;
}
""",
                encoding="ascii",
            )
            manifest.write_text(
                json.dumps(
                    {
                        "name": "elf.converter.test",
                        "uuid": "e8659d53-31de-4fd6-87b4-9678c805120f",
                        "build_hash": "auto",
                        "capabilities": 0,
                        "watchdog_timeout_ns": 1_000_000_000,
                    }
                ),
                encoding="utf-8",
            )
            subprocess.run(
                [
                    "clang",
                    "--target=aarch64-none-elf",
                    "-std=gnu11",
                    "-O0",
                    "-ffreestanding",
                    "-nostdlib",
                    "-fno-builtin",
                    "-fno-stack-protector",
                    "-fno-pic",
                    "-fno-pie",
                    f"-I{ROOT / 'include'}",
                    "-c",
                    str(source),
                    "-o",
                    str(elf),
                ],
                check=True,
                cwd=ROOT,
            )
            subprocess.run(
                [
                    "python3",
                    str(CONVERTER),
                    str(elf),
                    "--manifest",
                    str(manifest),
                    "--signature-size",
                    "64",
                    "-o",
                    str(image),
                ],
                check=True,
                cwd=ROOT,
                capture_output=True,
                text=True,
            )
            subprocess.run(
                ["python3", str(XOX_TOOL), "verify", str(image)],
                check=True,
                cwd=ROOT,
                capture_output=True,
                text=True,
            )
            fields = HEADER.unpack_from(image.read_bytes())
            self.assertGreater(fields[22], 0)
            self.assertGreater(fields[12] + fields[13], 0)

    @unittest.skipUnless(shutil.which("clang"), "clang is required")
    def test_rejects_unresolved_symbols(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            source = directory / "bad.c"
            elf = directory / "bad.o"
            manifest = directory / "manifest.json"
            source.write_text(
                "extern int external_call(void);\n"
                "int age_xox_entry(void) { return external_call(); }\n",
                encoding="ascii",
            )
            manifest.write_text(
                json.dumps(
                    {
                        "name": "elf.unresolved.test",
                        "uuid": "b3228e99-bc90-42c8-b7e2-8d3205507104",
                        "build_hash": "auto",
                        "capabilities": 0,
                        "watchdog_timeout_ns": 1,
                    }
                ),
                encoding="utf-8",
            )
            subprocess.run(
                ["clang", "--target=aarch64-none-elf", "-ffreestanding",
                 "-nostdlib", "-fno-pic", "-c", str(source), "-o", str(elf)],
                check=True,
                cwd=ROOT,
            )
            completed = subprocess.run(
                ["python3", str(CONVERTER), str(elf), "--manifest",
                 str(manifest), "--signature-size", "64", "-o",
                 str(directory / "bad.xox")],
                check=False,
                cwd=ROOT,
                capture_output=True,
                text=True,
            )
            self.assertNotEqual(completed.returncode, 0)
            self.assertIn("unresolved ELF symbol", completed.stderr)


if __name__ == "__main__":
    unittest.main()
