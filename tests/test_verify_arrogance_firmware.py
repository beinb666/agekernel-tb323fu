from __future__ import annotations

import importlib.util
import struct
import unittest
from pathlib import Path


SCRIPT = Path(__file__).parents[1] / "scripts" / "verify_arrogance_firmware.py"
SPEC = importlib.util.spec_from_file_location("verify_arrogance_firmware", SCRIPT)
assert SPEC and SPEC.loader
VERIFY = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(VERIFY)


def arm64_image(
    size: int, fill: int, *, text_offset: int = 0, image_size: int = 0
) -> bytes:
    blob = bytearray([fill] * size)
    struct.pack_into("<Q", blob, 8, text_offset)
    struct.pack_into("<Q", blob, 16, image_size)
    struct.pack_into("<I", blob, 56, VERIFY.ARM64_MAGIC)
    return bytes(blob)


def make_firmware(outer: bytes, inner: bytes) -> bytes:
    total_size = VERIFY.INNER_OFFSET + len(inner)
    patched_outer = bytearray(outer)
    struct.pack_into("<Q", patched_outer, 16, total_size)
    header = bytearray(VERIFY.FIRMWARE_HEADER_SIZE)
    struct.pack_into("<Q", header, 0, VERIFY.FIRMWARE_MAGIC)
    struct.pack_into("<I", header, 8, VERIFY.FIRMWARE_VERSION)
    struct.pack_into("<I", header, 12, VERIFY.FIRMWARE_HEADER_SIZE)
    struct.pack_into("<Q", header, 16, total_size)
    struct.pack_into("<Q", header, 24, len(inner))
    struct.pack_into("<Q", header, 32, len(inner) ^ 0xFFFFFFFFFFFFFFFF)
    struct.pack_into("<I", header, 40, VERIFY.crc32c(inner))
    struct.pack_into(
        "<I", header, 44, VERIFY.crc32c(header[: VERIFY.FIRMWARE_HEADER_PREFIX_SIZE])
    )
    return bytes(patched_outer) + bytes(header) + inner


def firmware_fixture() -> tuple[bytes, bytes, bytes, bytes]:
    outer = arm64_image(VERIFY.OUTER_SIZE, 0x11)
    kernel = arm64_image(256, 0x33)
    inner = arm64_image(128, 0x22) + kernel + bytes(32)
    return make_firmware(outer, inner), outer, inner, kernel


class VerifyArroganceFirmwareTests(unittest.TestCase):
    def test_valid_container(self) -> None:
        firmware, outer, inner, kernel = firmware_fixture()
        result = VERIFY.verify(
            firmware, outer=outer, inner_artifact=inner, kernel=kernel
        )
        self.assertEqual(result["kernel_offset"], 128)

    def test_rejects_size_header_mismatch(self) -> None:
        firmware, _, _, _ = firmware_fixture()
        corrupted = bytearray(firmware)
        struct.pack_into("<Q", corrupted, VERIFY.OUTER_SIZE + 24, 1)
        with self.assertRaisesRegex(ValueError, "checksum|inverse|payload"):
            VERIFY.verify(bytes(corrupted))

    def test_rejects_invalid_inner_header(self) -> None:
        firmware, _, _, _ = firmware_fixture()
        corrupted_inner = bytearray(firmware[VERIFY.INNER_OFFSET :])
        struct.pack_into("<I", corrupted_inner, 56, 0)
        corrupted = make_firmware(
            bytes(firmware[: VERIFY.OUTER_SIZE]), bytes(corrupted_inner)
        )
        with self.assertRaisesRegex(ValueError, "inner shell"):
            VERIFY.verify(corrupted)

    def test_rejects_nonmatching_artifact(self) -> None:
        firmware, outer, inner, kernel = firmware_fixture()
        with self.assertRaisesRegex(ValueError, "outer shell does not match"):
            VERIFY.verify(
                firmware,
                outer=outer[:-1] + b"\x00",
                inner_artifact=inner,
                kernel=kernel,
            )

    def test_accepts_text_offset_outside_artifact(self) -> None:
        image = arm64_image(VERIFY.ARM64_HEADER_SIZE, 0x44, text_offset=0x80000)
        self.assertEqual(VERIFY.arm64_text_offset(image, "fixture"), 0x80000)

    def test_accepts_runtime_image_size_larger_than_artifact(self) -> None:
        image = arm64_image(VERIFY.ARM64_HEADER_SIZE, 0x44, image_size=0x1000)
        self.assertEqual(VERIFY.arm64_memory_size(image, "fixture"), 0x1000)

    def test_rejects_duplicate_kernel(self) -> None:
        _, outer, inner, kernel = firmware_fixture()
        duplicated_inner = inner + kernel
        firmware = make_firmware(outer, duplicated_inner)
        with self.assertRaisesRegex(ValueError, "more than once"):
            VERIFY.verify(firmware, kernel=kernel)

    def test_rejects_kernel_overlapping_inner_header(self) -> None:
        kernel = arm64_image(256, 0x33)
        outer = arm64_image(VERIFY.OUTER_SIZE, 0x11)
        firmware = make_firmware(outer, kernel)
        with self.assertRaisesRegex(ValueError, "inner shell header"):
            VERIFY.verify(firmware, kernel=kernel)


if __name__ == "__main__":
    unittest.main()
