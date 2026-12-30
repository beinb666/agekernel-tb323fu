#!/usr/bin/env python3
"""Build the Arrogance firmware image with the kernel in front.

Layout inside the ABL Kernel region (the whole file is loaded at the region
base in one go):

    0x00000000  kernel Image            entered by the bootloader as usual
    0x04000000  outer shell   (16 KiB)  AGE entry
    0x04004000  firmware manifest
    0x04004080  inner shell

The kernel keeps the region base, so Linux is entered where the bootloader
already expects it, and AGE occupies the tail of the same region -- memory the
loaded image itself covers, which no firmware reservation can collide with.
Nothing is relocated at boot: the outer shell validates the manifest and branches
straight into the inner shell, which restores the kernel entry branch it hooked.
"""

from __future__ import annotations

import argparse
import hashlib
import os
import struct
import tempfile
from pathlib import Path


OUTER_SIZE = 0x4000
HEADER_SIZE = 64
HEADER_PREFIX_SIZE = 44
INNER_OFFSET = 0x5000  # OUTER_SIZE + HEADER_SIZE rounded up to a 4 KiB page:
# the inner shell's .text must start page aligned for age_mmu_set_range().
MAGIC = 0x0000315746454741
VERSION = 1
ARM64_MAGIC = 0x644D5241
MAX_INNER_SIZE = 6 * 1024 * 1024
CRC32C_POLYNOMIAL = 0x82F63B78

# Entry trampoline inside the outer shell, right behind the 64-byte Image header
# that outer_header.S emits.
AGE_ENTRY_OFFSET = 0x40

# Manifest fields past the CRC-covered prefix carrying the branch hook that was
# applied to the kernel.
KERNEL_HOOK_WORD_OFFSET = 48
KERNEL_HOOK_OFFSET = 52


def make_crc32c_table() -> tuple[int, ...]:
    table: list[int] = []
    for value in range(256):
        crc = value
        for _ in range(8):
            crc = (crc >> 1) ^ (CRC32C_POLYNOMIAL if crc & 1 else 0)
        table.append(crc)
    return tuple(table)


CRC32C_TABLE = make_crc32c_table()


def crc32c(blob: bytes) -> int:
    crc = 0xFFFFFFFF
    for byte in blob:
        crc = CRC32C_TABLE[(crc ^ byte) & 0xFF] ^ (crc >> 8)
    return crc ^ 0xFFFFFFFF


def arm64_image(blob: bytes, label: str) -> None:
    if len(blob) < 64 or struct.unpack_from("<I", blob, 56)[0] != ARM64_MAGIC:
        raise ValueError(f"{label} is not an ARM64 Image")


def encode_b(target: int, base: int, offset: int) -> int:
    """Encode ``b target`` for the word executed at base + offset."""
    delta = target - (base + offset)
    if delta % 4 or not -(1 << 27) <= delta < (1 << 27):
        raise ValueError(
            f"branch {base + offset:#x} -> {target:#x} is out of range")
    return 0x14000000 | ((delta >> 2) & 0x03FFFFFF)


def hook_kernel(kernel: bytes, kernel_base: int,
                age_addr: int) -> tuple[bytes, int, int]:
    """Point the kernel's entry branch at the AGE trampoline.

    A Linux arm64 Image opens with ``ccmp x18, #0, #0xd, pl``, whose encoding
    spells "MZ" for UEFI; overwriting it would destroy the PE signature a
    bootloader may look for, so the redirect goes into the branch right behind
    it.  Kernels built without the EFI stub start with that branch directly.
    """
    code0 = struct.unpack_from("<I", kernel, 0)[0]
    if code0 >> 26 == 0x05:
        offset = 0
    elif struct.unpack_from("<I", kernel, 4)[0] >> 26 == 0x05:
        offset = 4
    else:
        raise ValueError("kernel entry does not start with a branch")

    original = struct.unpack_from("<I", kernel, offset)[0]
    patched = bytearray(kernel)
    struct.pack_into("<I", patched, offset,
                     encode_b(age_addr + AGE_ENTRY_OFFSET, kernel_base, offset))
    return bytes(patched), original, offset


def build_firmware(kernel: bytes, outer: bytes, inner: bytes, kernel_base: int,
                   age_addr: int, kernel_window: int) -> bytes:
    if len(outer) != OUTER_SIZE:
        raise ValueError(f"outer shell must be exactly {OUTER_SIZE} bytes")
    if not inner or len(inner) > MAX_INNER_SIZE:
        raise ValueError("inner shell size is outside the permitted range")
    if not kernel:
        raise ValueError("kernel image is empty")
    if len(kernel) > kernel_window:
        raise ValueError("kernel does not fit the kernel window")
    arm64_image(kernel, "kernel")
    arm64_image(outer, "outer shell")
    arm64_image(inner, "inner shell")

    patched_kernel, original_entry, entry_offset = hook_kernel(
        kernel, kernel_base, age_addr)

    bundle_size = INNER_OFFSET + len(inner)
    patched_outer = bytearray(outer)
    struct.pack_into("<Q", patched_outer, 16, bundle_size)

    header = bytearray(HEADER_SIZE)
    struct.pack_into("<Q", header, 0, MAGIC)
    struct.pack_into("<I", header, 8, VERSION)
    struct.pack_into("<I", header, 12, HEADER_SIZE)
    struct.pack_into("<Q", header, 16, bundle_size)
    struct.pack_into("<Q", header, 24, len(inner))
    struct.pack_into("<Q", header, 32, len(inner) ^ 0xFFFFFFFFFFFFFFFF)
    struct.pack_into("<I", header, 40, crc32c(inner))
    struct.pack_into("<I", header, 44, crc32c(header[:HEADER_PREFIX_SIZE]))
    # These two sit past the CRC-covered prefix, so the digest above still
    # covers exactly the fields it always did.
    struct.pack_into("<I", header, KERNEL_HOOK_WORD_OFFSET, original_entry)
    struct.pack_into("<I", header, KERNEL_HOOK_OFFSET, entry_offset)

    padding = bytes(kernel_window - len(patched_kernel))
    bundle_padding = bytes(INNER_OFFSET - OUTER_SIZE - HEADER_SIZE)
    return (patched_kernel + padding + bytes(patched_outer) + bytes(header)
            + bundle_padding + inner)


def atomic_write(path: Path, content: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary_name: str | None = None
    try:
        with tempfile.NamedTemporaryFile(
            mode="wb", dir=path.parent, prefix=f".{path.name}.", delete=False
        ) as temporary:
            temporary_name = temporary.name
            temporary.write(content)
            temporary.flush()
            os.fsync(temporary.fileno())
        os.replace(temporary_name, path)
        temporary_name = None
    finally:
        if temporary_name is not None:
            try:
                os.unlink(temporary_name)
            except FileNotFoundError:
                pass


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--kernel-base", required=True,
                        type=lambda value: int(value, 0))
    parser.add_argument("--age-addr", required=True,
                        type=lambda value: int(value, 0))
    parser.add_argument("--kernel-window", type=lambda value: int(value, 0),
                        default=0x04000000)
    parser.add_argument("--outer", required=True, type=Path)
    parser.add_argument("--inner", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()

    try:
        kernel = args.kernel.read_bytes()
        outer = args.outer.read_bytes()
        inner = args.inner.read_bytes()
        firmware = build_firmware(kernel, outer, inner, args.kernel_base,
                                  args.age_addr, args.kernel_window)
        atomic_write(args.output, firmware)
    except (OSError, ValueError) as exc:
        parser.error(str(exc))

    print(f"OK: {args.output} ({len(firmware)} bytes)")
    print(f"  kernel: {len(kernel)} bytes at {args.kernel_base:#x}")
    print(f"  age:    {args.age_addr:#x}, inner {len(inner)} bytes, "
          f"crc32c=0x{crc32c(inner):08x}")
    print(f"  sha256: {hashlib.sha256(firmware).hexdigest()}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
