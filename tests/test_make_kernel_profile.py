from __future__ import annotations

import argparse
import importlib.util
import struct
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch


ROOT = Path(__file__).parents[1]
SPEC = importlib.util.spec_from_file_location(
    "make_kernel_profile", ROOT / "scripts" / "make_kernel_profile.py")
assert SPEC and SPEC.loader
PROFILE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(PROFILE)


class KernelProfileGeneratorTests(unittest.TestCase):
    def test_btf_json_offsets(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "btf.json"
            path.write_text(
                '{"types":[{"kind":"STRUCT","name":"mm_struct",'
                '"members":[{"name":"pgd","bit_offset":128}]}]}',
                encoding="ascii")
            parsed = PROFILE.btf_members(path)
        self.assertEqual(parsed["mm_struct"]["pgd"], 16)

    def test_dwarf_member_offsets(self) -> None:
        dwarf = """
  0x00000000: DW_TAG_structure_type
             DW_AT_name (\"task_struct\")
    0x00000001: DW_TAG_member
             DW_AT_name (\"tasks\")
             DW_AT_data_member_location (0x10)
"""
        with patch.object(PROFILE, "run", return_value=dwarf):
            members = PROFILE.dwarf_type("llvm-dwarfdump", Path("vmlinux"),
                                         "task_struct")
        self.assertEqual(members, {"tasks": 0x10})

    def test_profile_encoding_and_model_flags(self) -> None:
        args = argparse.Namespace(
            physical_start=0, physical_end=0x200000,
            kernel_root_pa=0x1000, page_offset=0xFFFF000000000000,
            init_task_va=None, modules_head_va=None, kimage_vaddr=0,
            kimage_voffset=0, page_shift=12, levels=4, pa_bits=48,
            clock_hz=100, mm_mt_root_relative=8, module_name_size=56)
        offsets = {name: 8 for name in PROFILE.OFFSET_NAMES}
        offsets["module_name_size"] = 48
        blob = PROFILE.pack_profile(
            args, offsets, {"init_task": 0xFFFF000000010000,
                            "modules": 0xFFFF000000020000},
            bytes(range(20)), {})
        self.assertEqual(len(blob), 256)
        magic, version, size, flags = struct.unpack_from("<IIII", blob)
        self.assertEqual((magic, version, size),
                         (PROFILE.MAGIC, PROFILE.VERSION, 256))
        self.assertTrue(flags & PROFILE.HAS_VMA_MODEL)
        self.assertTrue(flags & PROFILE.HAS_MODULE_MODEL)
        self.assertEqual(struct.unpack_from("<I", blob, 112)[0], 100)
        self.assertEqual(struct.unpack_from("<Q", blob, 248)[0],
                         0xFFFF000000020000)


if __name__ == "__main__":
    unittest.main()
