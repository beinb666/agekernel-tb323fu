from __future__ import annotations

import importlib.util
import struct
import sys
import unittest
from pathlib import Path


SCRIPT = Path(__file__).parents[1] / "scripts" / "repack_boot_v4.py"
SPEC = importlib.util.spec_from_file_location("repack_boot_v4", SCRIPT)
assert SPEC and SPEC.loader
REPACK = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = REPACK
SPEC.loader.exec_module(REPACK)


def boot_v4_fixture(
    kernel: bytes = b"K" * 5000,
    ramdisk: bytes = b"R" * 3000,
    signature: bytes = b"S" * 4096,
    partition_size: int = 32768,
) -> bytes:
    header = bytearray(REPACK.BOOT_PAGE_SIZE)
    header[:8] = REPACK.BOOT_MAGIC
    struct.pack_into("<I", header, REPACK.KERNEL_SIZE_OFFSET, len(kernel))
    struct.pack_into("<I", header, REPACK.RAMDISK_SIZE_OFFSET, len(ramdisk))
    struct.pack_into(
        "<I", header, REPACK.HEADER_SIZE_OFFSET, REPACK.BOOT_HEADER_V4_SIZE
    )
    struct.pack_into("<I", header, REPACK.HEADER_VERSION_OFFSET, 4)
    struct.pack_into("<I", header, REPACK.SIGNATURE_SIZE_OFFSET, len(signature))

    image = bytearray(header)
    image.extend(kernel)
    image.extend(bytes(REPACK.align_up(len(image)) - len(image)))
    image.extend(ramdisk)
    image.extend(bytes(REPACK.align_up(len(image)) - len(image)))
    image.extend(signature)
    if len(image) > partition_size:
        raise ValueError("fixture partition is too small")
    image.extend(b"F" * (partition_size - len(image)))
    return bytes(image)


class RepackBootV4Tests(unittest.TestCase):
    def test_replaces_kernel_and_removes_signatures(self) -> None:
        template = boot_v4_fixture()
        replacement = b"G" * 7000
        output = REPACK.repack_unsigned(template, replacement)
        parsed = REPACK.parse_boot_v4(output)

        self.assertEqual(parsed.kernel, replacement)
        self.assertEqual(parsed.ramdisk, b"R" * 3000)
        self.assertEqual(parsed.signature_size, 0)
        self.assertLess(len(output), len(template))
        self.assertNotIn(b"S" * 64, output)
        self.assertNotIn(b"F" * 64, output)

    def test_preserves_header_fields_outside_sizes(self) -> None:
        template = bytearray(boot_v4_fixture())
        template[48:64] = b"console=ttyS0\0\0\0"
        output = REPACK.repack_unsigned(bytes(template), b"G" * 4096)
        self.assertEqual(output[48:64], template[48:64])

    def test_supports_boot_v4_without_ramdisk(self) -> None:
        template = boot_v4_fixture(ramdisk=b"")
        replacement = b"G" * 7000
        output = REPACK.repack_unsigned(template, replacement)
        parsed = REPACK.parse_boot_v4(output)
        self.assertEqual(parsed.kernel, replacement)
        self.assertEqual(parsed.ramdisk, b"")

    def test_rejects_non_v4_template(self) -> None:
        template = bytearray(boot_v4_fixture())
        struct.pack_into("<I", template, REPACK.HEADER_VERSION_OFFSET, 3)
        with self.assertRaisesRegex(ValueError, "expected boot header v4"):
            REPACK.repack_unsigned(bytes(template), b"G")

    def test_rejects_truncated_declared_kernel(self) -> None:
        template = bytearray(REPACK.BOOT_PAGE_SIZE)
        template[:8] = REPACK.BOOT_MAGIC
        struct.pack_into("<I", template, REPACK.KERNEL_SIZE_OFFSET, 4096)
        struct.pack_into(
            "<I",
            template,
            REPACK.HEADER_SIZE_OFFSET,
            REPACK.BOOT_HEADER_V4_SIZE,
        )
        struct.pack_into("<I", template, REPACK.HEADER_VERSION_OFFSET, 4)
        with self.assertRaisesRegex(ValueError, "kernel extends beyond"):
            REPACK.parse_boot_v4(bytes(template))

    def test_rejects_output_larger_than_template_capacity(self) -> None:
        template = boot_v4_fixture(partition_size=24576)
        with self.assertRaisesRegex(ValueError, "exceeding"):
            REPACK.repack_unsigned(template, b"G" * 24000)


if __name__ == "__main__":
    unittest.main()
