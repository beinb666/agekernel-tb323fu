#!/usr/bin/env python3
"""Validate the Arrogance firmware container and its embedded ARM64 images."""

from __future__ import annotations

import argparse
import hashlib
import struct
from pathlib import Path


OUTER_SIZE = 0x4000
FIRMWARE_HEADER_SIZE = 64
FIRMWARE_HEADER_PREFIX_SIZE = 44
INNER_OFFSET = 0x5000
MAX_INNER_SIZE = 6 * 1024 * 1024
MAX_KERNEL_SIZE = 64 * 1024 * 1024
# The kernel occupies the front of the image; the AGE bundle follows at this
# offset, which is where the bootloader-loaded image puts it.
KERNEL_WINDOW = MAX_KERNEL_SIZE
KERNEL_HOOK_WORD_OFFSET = 48
KERNEL_HOOK_OFFSET_OFFSET = 52
ARM64_MAGIC = 0x644D5241
ARM64_HEADER_SIZE = 64
FIRMWARE_MAGIC = 0x0000315746454741
FIRMWARE_VERSION = 1
CRC32C_POLYNOMIAL = 0x82F63B78


def make_crc32c_table() -> tuple[int, ...]:
    table: list[int] = []
    for value in range(256):
        crc = value
        for _ in range(8):
            crc = (crc >> 1) ^ (CRC32C_POLYNOMIAL if crc & 1 else 0)
        table.append(crc)
    return tuple(table)


CRC32C_TABLE = make_crc32c_table()


def read_u64_le(blob: bytes, offset: int) -> int:
    if offset < 0 or offset + 8 > len(blob):
        raise ValueError(f"u64 at 0x{offset:x} is outside the image")
    return struct.unpack_from("<Q", blob, offset)[0]


def read_u32_le(blob: bytes, offset: int) -> int:
    if offset < 0 or offset + 4 > len(blob):
        raise ValueError(f"u32 at 0x{offset:x} is outside the image")
    return struct.unpack_from("<I", blob, offset)[0]


def crc32c(blob: bytes) -> int:
    crc = 0xFFFFFFFF
    for byte in blob:
        crc = CRC32C_TABLE[(crc ^ byte) & 0xFF] ^ (crc >> 8)
    return crc ^ 0xFFFFFFFF


def arm64_header(blob: bytes, label: str) -> tuple[int, int, int]:
    if len(blob) < ARM64_HEADER_SIZE:
        raise ValueError(f"{label} is smaller than an ARM64 Image header")
    if read_u32_le(blob, 56) != ARM64_MAGIC:
        raise ValueError(f"{label} does not contain an ARM64 Image header")
    text_offset = read_u64_le(blob, 8)
    image_size = read_u64_le(blob, 16)
    flags = read_u64_le(blob, 24)
    if image_size and image_size < ARM64_HEADER_SIZE:
        raise ValueError(f"{label} header image size is smaller than its header")
    return text_offset, image_size, flags


def arm64_text_offset(blob: bytes, label: str) -> int:
    return arm64_header(blob, label)[0]


def arm64_memory_size(blob: bytes, label: str) -> int:
    image_size = arm64_header(blob, label)[1]
    return max(len(blob), image_size)


def require_equal(actual: bytes, expected: bytes, label: str) -> None:
    if actual != expected:
        raise ValueError(f"{label} does not match its standalone build artifact")


def find_unique(haystack: bytes, needle: bytes, label: str) -> int:
    if not needle:
        raise ValueError(f"{label} is empty")
    offset = haystack.find(needle)
    if offset < 0:
        raise ValueError(f"{label} is not embedded in the inner image")
    if haystack.find(needle, offset + 1) >= 0:
        raise ValueError(f"{label} occurs more than once in the inner image")
    return offset


def verify(
    firmware: bytes,
    *,
    outer: bytes | None = None,
    inner_artifact: bytes | None = None,
    kernel: bytes | None = None,
) -> dict[str, int | str]:
    if len(firmware) < INNER_OFFSET + ARM64_HEADER_SIZE:
        raise ValueError(f"image is too small ({len(firmware)} bytes)")

    bundle = KERNEL_WINDOW
    outer_image = firmware[bundle:bundle + OUTER_SIZE]
    outer_text_offset = arm64_text_offset(outer_image, "outer shell")
    header = firmware[bundle + OUTER_SIZE:bundle + OUTER_SIZE + FIRMWARE_HEADER_SIZE]
    if read_u64_le(header, 0) != FIRMWARE_MAGIC:
        raise ValueError("firmware manifest magic is invalid")
    if read_u32_le(header, 8) != FIRMWARE_VERSION:
        raise ValueError("firmware manifest version is unsupported")
    if read_u32_le(header, 12) != FIRMWARE_HEADER_SIZE:
        raise ValueError("firmware manifest size is invalid")
    if read_u32_le(header, 44) != crc32c(header[:FIRMWARE_HEADER_PREFIX_SIZE]):
        raise ValueError("firmware manifest checksum is invalid")
    total_size = read_u64_le(header, 16)
    inner_size = read_u64_le(header, 24)
    inner_size_inverse = read_u64_le(header, 32)
    inner_crc32c = read_u32_le(header, 40)
    inner = firmware[bundle + INNER_OFFSET:]

    if inner_size == 0 or inner_size > MAX_INNER_SIZE:
        raise ValueError(f"inner size is outside the permitted range: {inner_size}")
    if inner_size_inverse != inner_size ^ 0xFFFFFFFFFFFFFFFF:
        raise ValueError("inner size inverse does not match")
    if total_size != INNER_OFFSET + len(inner) or read_u64_le(outer_image, 16) != total_size:
        raise ValueError("firmware total size does not match the AGE bundle")
    if inner_size != len(inner):
        raise ValueError(
            f"inner size header ({inner_size}) does not match payload ({len(inner)})"
        )
    if crc32c(inner) != inner_crc32c:
        raise ValueError("inner CRC32C does not match")

    inner_text_offset = arm64_text_offset(inner, "inner shell")
    if outer is not None:
        patched_outer = bytearray(outer)
        if len(patched_outer) >= ARM64_HEADER_SIZE:
            struct.pack_into("<Q", patched_outer, 16, total_size)
        require_equal(outer_image, bytes(patched_outer), "outer shell")
    if inner_artifact is not None:
        require_equal(inner, inner_artifact, "inner shell")

    hook_word = read_u32_le(header, KERNEL_HOOK_WORD_OFFSET)
    hook_offset = read_u32_le(header, KERNEL_HOOK_OFFSET_OFFSET)
    if hook_offset not in (0, 4):
        raise ValueError(f"kernel hook offset is unsupported: {hook_offset}")
    kernel_region = firmware[:bundle]
    hooked = read_u32_le(firmware, hook_offset)
    if hooked >> 26 != 0x05:
        raise ValueError("kernel entry hook is not a branch")

    if kernel is not None:
        if len(kernel) == 0 or len(kernel) > KERNEL_WINDOW:
            raise ValueError(f"kernel size is outside the permitted range: {len(kernel)}")
        if arm64_memory_size(kernel, "kernel") > MAX_KERNEL_SIZE:
            raise ValueError("kernel runtime image exceeds the permitted range")
        if read_u32_le(kernel, hook_offset) != hook_word:
            raise ValueError("manifest does not carry the kernel entry word it replaced")
        stripped = bytearray(kernel_region[:len(kernel)])
        struct.pack_into("<I", stripped, hook_offset,
                         read_u32_le(kernel, hook_offset))
        require_equal(bytes(stripped), kernel, "kernel")
        if read_u32_le(kernel, hook_offset) == hooked:
            raise ValueError("kernel entry branch was not redirected to AGE")
        if any(kernel_region[len(kernel):]):
            raise ValueError("kernel padding behind the image is not zero")

    return {
        "firmware_size": len(firmware),
        "inner_size": inner_size,
        "outer_text_offset": outer_text_offset,
        "inner_text_offset": inner_text_offset,
        "kernel_hook_offset": hook_offset,
        "sha256": hashlib.sha256(firmware).hexdigest(),
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("firmware", type=Path)
    parser.add_argument("--outer", type=Path)
    parser.add_argument("--inner", type=Path)
    parser.add_argument("--kernel", type=Path)
    args = parser.parse_args()

    try:
        result = verify(
            args.firmware.read_bytes(),
            outer=args.outer.read_bytes() if args.outer else None,
            inner_artifact=args.inner.read_bytes() if args.inner else None,
            kernel=args.kernel.read_bytes() if args.kernel else None,
        )
    except (OSError, ValueError) as exc:
        parser.error(str(exc))

    print(f"OK: {args.firmware} ({result['firmware_size']} bytes)")
    print(f"  outer: {OUTER_SIZE} bytes, text_offset=0x{result['outer_text_offset']:x}")
    print(
        f"  inner: {result['inner_size']} bytes, "
        f"text_offset=0x{result['inner_text_offset']:x}"
    )
    if result["kernel_hook_offset"] >= 0:
        print(f"  kernel: hooked at +0x{result['kernel_hook_offset']:x}, "
              f"AGE at +0x{KERNEL_WINDOW:x}")
    print(f"  sha256: {result['sha256']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
