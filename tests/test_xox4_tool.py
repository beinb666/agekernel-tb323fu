from __future__ import annotations

import json
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).parents[1]
TOOL = ROOT / "scripts" / "xox4_tool.py"
HEADER = struct.Struct("<6IQ11Q2IQ2I2Q2I")


class Xox4ToolTests(unittest.TestCase):
    def run_tool(self, *arguments: str, check: bool = True) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            ["python3", str(TOOL), *arguments],
            cwd=ROOT,
            check=check,
            capture_output=True,
            text=True,
        )

    def test_pack_attach_and_verify(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            text = directory / "text.bin"
            data = directory / "data.bin"
            manifest = directory / "manifest.json"
            imports = directory / "imports.json"
            relocations = directory / "relocations.json"
            unsigned = directory / "unsigned.xox"
            signed_data = directory / "signed.bin"
            signature = directory / "signature.bin"
            signed = directory / "signed.xox"
            text.write_bytes(bytes.fromhex("1f2003d5c0035fd61f2003d5c0035fd6"))
            data.write_bytes(b"\0" * 8)
            manifest.write_text(
                json.dumps(
                    {
                        "name": "tool.test",
                        "uuid": "0e40db7b-0d14-432b-a2d7-884f43304cc4",
                        "build_hash": "auto",
                        "capabilities": 0,
                        "watchdog_timeout_ns": 1_000_000_000,
                    }
                ),
                encoding="utf-8",
            )
            imports.write_text(
                json.dumps(
                    [
                        {
                            "service_uuid": "891ae11b-d8b6-4aa2-914d-f68bd92109c0",
                            "minimum_version": "1.0",
                        }
                    ]
                ),
                encoding="utf-8",
            )
            relocations.write_text(
                json.dumps(
                    [
                        {
                            "target_section": "data",
                            "type": "abs64",
                            "offset": 8,
                            "symbol_kind": "import",
                            "symbol_index": 0,
                        }
                    ]
                ),
                encoding="utf-8",
            )
            self.run_tool(
                "pack",
                "--text",
                str(text),
                "--data",
                str(data),
                "--bss-size",
                "8",
                "--manifest",
                str(manifest),
                "--imports",
                str(imports),
                "--relocations",
                str(relocations),
                "--signature-size",
                "64",
                "--signed-data-output",
                str(signed_data),
                "--output",
                str(unsigned),
            )
            blob = unsigned.read_bytes()
            fields = HEADER.unpack_from(blob)
            signature_offset = fields[24]
            signature_size = fields[25]
            self.assertEqual(signature_size, 64)
            self.assertEqual(signed_data.read_bytes(), blob[:signature_offset])
            self.run_tool("verify", str(unsigned))

            signature.write_bytes(b"\x5a" * signature_size)
            self.run_tool(
                "attach-signature",
                str(unsigned),
                str(signature),
                "--output",
                str(signed),
            )
            signed_blob = signed.read_bytes()
            self.assertEqual(signed_blob[:signature_offset], blob[:signature_offset])
            self.assertEqual(signed_blob[signature_offset:], signature.read_bytes())
            self.run_tool("verify", str(signed))

            signature_tampered = bytearray(signed_blob)
            signature_tampered[-1] ^= 0xFF
            signed.write_bytes(signature_tampered)
            self.run_tool("verify", str(signed))

            prefix_tampered = bytearray(signed_blob)
            prefix_tampered[fields[7]] ^= 0xFF
            signed.write_bytes(prefix_tampered)
            completed = self.run_tool("verify", str(signed), check=False)
            self.assertNotEqual(completed.returncode, 0)
            self.assertIn("checksum mismatch", completed.stderr)


if __name__ == "__main__":
    unittest.main()
