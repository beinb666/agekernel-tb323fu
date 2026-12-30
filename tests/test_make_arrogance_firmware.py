from __future__ import annotations

import importlib.util
import struct
import unittest
from pathlib import Path


SCRIPT = Path(__file__).parents[1] / "scripts" / "make_arrogance_firmware.py"
SPEC = importlib.util.spec_from_file_location("make_arrogance_firmware", SCRIPT)
assert SPEC and SPEC.loader
FIRMWARE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(FIRMWARE)


def arm64_image(size: int, fill: int) -> bytes:
    image = bytearray([fill] * size)
    struct.pack_into("<I", image, 56, FIRMWARE.ARM64_MAGIC)
    return bytes(image)


class MakeArroganceFirmwareTests(unittest.TestCase):
    def test_builds_self_describing_container(self) -> None:
        outer = arm64_image(FIRMWARE.OUTER_SIZE, 0x11)
        inner = arm64_image(4096, 0x22)
        result = FIRMWARE.build_firmware(outer, inner)
        header = result[FIRMWARE.OUTER_SIZE : FIRMWARE.INNER_OFFSET]

        self.assertEqual(len(result), FIRMWARE.INNER_OFFSET + len(inner))
        self.assertEqual(struct.unpack_from("<Q", result, 16)[0], len(result))
        self.assertEqual(struct.unpack_from("<Q", header, 0)[0], FIRMWARE.MAGIC)
        self.assertEqual(struct.unpack_from("<Q", header, 16)[0], len(result))
        self.assertEqual(struct.unpack_from("<Q", header, 24)[0], len(inner))
        self.assertEqual(
            struct.unpack_from("<I", header, 40)[0], FIRMWARE.crc32c(inner)
        )
        self.assertEqual(
            struct.unpack_from("<I", header, 44)[0],
            FIRMWARE.crc32c(header[: FIRMWARE.HEADER_PREFIX_SIZE]),
        )

    def test_rejects_wrong_outer_size(self) -> None:
        with self.assertRaisesRegex(ValueError, "outer shell"):
            FIRMWARE.build_firmware(
                arm64_image(FIRMWARE.OUTER_SIZE - 1, 0x11),
                arm64_image(4096, 0x22),
            )

    def test_rejects_invalid_inner_header(self) -> None:
        with self.assertRaisesRegex(ValueError, "inner shell"):
            FIRMWARE.build_firmware(
                arm64_image(FIRMWARE.OUTER_SIZE, 0x11), bytes(4096)
            )


if __name__ == "__main__":
    unittest.main()
