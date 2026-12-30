from __future__ import annotations

import importlib.util
import sys
import unittest
from pathlib import Path


ROOT = Path(__file__).parents[1]
SCRIPT = ROOT / "scripts" / "analyze_boot_layout.py"
SPEC = importlib.util.spec_from_file_location("analyze_boot_layout", SCRIPT)
assert SPEC and SPEC.loader
ANALYZE = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = ANALYZE
SPEC.loader.exec_module(ANALYZE)


class AnalyzeBootLayoutTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.maps = [
            ANALYZE.memory_regions_from_xbl_config(
                (ROOT / "images" / name).read_bytes()
            )
            for name in ("xbl_config_a.img", "xbl_config_b.img")
        ]

    def test_real_abl_container_layout(self) -> None:
        for name in ("abl_a.img", "abl_b.img"):
            image = ANALYZE.parse_abl_elf((ROOT / "images" / name).read_bytes())
            self.assertEqual(image.entry, 0x9FA00000)
            self.assertEqual(image.load_start, 0x9FA00000)
            self.assertEqual(image.load_size, 0x42000)

    def test_current_layout_fits_both_slots(self) -> None:
        errors = ANALYZE.validate_layout(
            self.maps,
            kernel_start=0xA8000000,
            kernel_size=0x10000000,
            age_start=0x83000000,
            age_size=0x06000000,
            module_heap_start=0xE0000000,
            module_heap_size=0x0C800000,
        )
        self.assertEqual(errors, [])

    def test_module_heap_overlap_is_rejected(self) -> None:
        errors = ANALYZE.validate_layout(
            self.maps,
            kernel_start=0xA8000000,
            kernel_size=0x10000000,
            age_start=0x83000000,
            age_size=0x06000000,
            module_heap_start=0xFC800000,
            module_heap_size=0x02000000,
        )
        self.assertTrue(
            any("module heap overlaps Display_Reserved" in error
                for error in errors)
        )

    def test_old_layout_overlaps_slot_a_pil(self) -> None:
        errors = ANALYZE.validate_layout(
            self.maps,
            kernel_start=0xA8000000,
            kernel_size=0x10000000,
            age_start=0x8A000000,
            age_size=45 * 1024 * 1024,
        )
        self.assertTrue(any("PIL_Reserved" in error for error in errors))

    def test_wrong_kernel_base_is_rejected(self) -> None:
        errors = ANALYZE.validate_layout(
            self.maps,
            kernel_start=0x80000000,
            kernel_size=0x10000000,
            age_start=0x83000000,
            age_size=0x06000000,
        )
        self.assertTrue(any("Kernel is" in error for error in errors))

    def test_runtime_dtb_layout_accepts_separate_ram_banks(self) -> None:
        layout = ANALYZE.RuntimeLayout(
            memory=[
                ANALYZE.MemoryRegion("low", 0x80000000, 0x80000000),
                ANALYZE.MemoryRegion("high", 0x840000000, 0x140000000),
            ],
            reserved=[
                ANALYZE.MemoryRegion("firmware", 0xE0000000, 0x01000000),
            ],
            initrd=ANALYZE.MemoryRegion("initrd", 0xB6000000, 0x02000000),
        )
        errors = ANALYZE.validate_runtime_layout(
            layout,
            kernel_start=0xA8000000,
            kernel_size=0x10000000,
            age_start=0xF2000000,
            age_size=0x06000000,
            module_heap_start=0x840000000,
            module_heap_size=0x0C800000,
        )
        self.assertEqual(errors, [])

    def test_runtime_dtb_layout_rejects_reserved_overlap(self) -> None:
        layout = ANALYZE.RuntimeLayout(
            memory=[ANALYZE.MemoryRegion("ram", 0x80000000, 0x80000000)],
            reserved=[
                ANALYZE.MemoryRegion("modem", 0xF2000000, 0x01000000),
            ],
            initrd=None,
        )
        errors = ANALYZE.validate_runtime_layout(
            layout,
            kernel_start=0xA8000000,
            kernel_size=0x10000000,
            age_start=0xF2000000,
            age_size=0x06000000,
            module_heap_start=0xC0000000,
            module_heap_size=0x02000000,
        )
        self.assertTrue(any("overlaps modem" in error for error in errors))


if __name__ == "__main__":
    unittest.main()
